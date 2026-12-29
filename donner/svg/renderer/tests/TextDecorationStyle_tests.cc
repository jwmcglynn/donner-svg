/// @file
/// `text-decoration-style` geometry and `text-decoration-color` paint, compared exactly against
/// independently authored scenes. The proportions follow the documented Donner rules on
/// \ref donner::svg::TextDecorationStyle.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/components/text/ComputedTextComponent.h"
#include "donner/svg/renderer/PlacedTextGeometry.h"
#include "donner/svg/renderer/tests/DecorationTestScene.h"
#include "donner/svg/renderer/tests/ImageComparisonTestFixture.h"
#include "donner/svg/text/TextEngine.h"

namespace donner::svg {
namespace {

using tests::DecorationDocument;
using tests::RenderDecorationScene;

constexpr std::string_view kRedGlyphs =
    "<rect x='10' y='38' width='1' height='2' fill='red'/>"
    "<rect x='20' y='38' width='1' height='2' fill='red'/>";

/// A two-glyph run from x=10 to x=30 at baseline 40 with a 2px decoration of the given style.
std::string DecoratedText(std::string_view decoration, std::string_view extraAttributes = "") {
  return "<text x='10' y='40' font-size='20' fill='red' " + std::string(extraAttributes) +
         " style='text-decoration:" + std::string(decoration) +
         ";text-decoration-thickness:2px'>XX</text>";
}

TEST(TextDecorationStyle, SolidIsOneBand) {
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(DecoratedText("underline solid")),
      RenderDecorationScene("<rect x='10' y='41' width='20' height='2' fill='red'/>" +
                            std::string(kRedGlyphs)),
      "decoration_style_solid", editor::tests::PixelmatchIdentityParams());
}

TEST(TextDecorationStyle, DoubleAddsASecondBandAwayFromTheText) {
  struct Case {
    const char* line;
    int first;
    int second;
    bool beneathText;
  };
  // Underline grows down, overline grows up, and line-through straddles its solid position.
  for (const Case& c : {Case{"underline", 41, 45, true}, Case{"overline", 23, 19, true},
                        Case{"line-through", 31, 35, false}}) {
    SCOPED_TRACE(c.line);
    const std::string bands = "<rect x='10' y='" + std::to_string(c.first) +
                              "' width='20' height='2' fill='red'/><rect x='10' y='" +
                              std::to_string(c.second) + "' width='20' height='2' fill='red'/>";
    editor::tests::CompareBitmapToBitmap(
        RenderDecorationScene(DecoratedText(std::string(c.line) + " double")),
        RenderDecorationScene(c.beneathText ? bands + std::string(kRedGlyphs)
                                            : std::string(kRedGlyphs) + bands),
        c.line, editor::tests::PixelmatchIdentityParams());
  }
}

TEST(TextDecorationStyle, DashedRepeatsThreeThicknessDashesEveryFive) {
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(DecoratedText("underline dashed")),
      RenderDecorationScene("<rect x='10' y='41' width='6' height='2' fill='red'/>"
                            "<rect x='20' y='41' width='6' height='2' fill='red'/>" +
                            std::string(kRedGlyphs)),
      "decoration_style_dashed", editor::tests::PixelmatchIdentityParams());
}

TEST(TextDecorationStyle, BlinkKeepsTheOtherLinesAndDrawsNothing) {
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(DecoratedText("underline blink")),
      RenderDecorationScene("<rect x='10' y='41' width='20' height='2' fill='red'/>" +
                            std::string(kRedGlyphs)),
      "decoration_underline_blink", editor::tests::PixelmatchIdentityParams());
  editor::tests::CompareBitmapToBitmap(RenderDecorationScene(DecoratedText("blink")),
                                       RenderDecorationScene(kRedGlyphs), "decoration_blink",
                                       editor::tests::PixelmatchIdentityParams());
}

/// `sideways-*` text is horizontal text turned by a quarter turn, with its decorations.
TEST(TextDecorationStyle, SidewaysWritingModesTurnHorizontalDecorations) {
  struct Case {
    std::string_view mode;
    std::string_view matrix;
  };
  for (const Case& c : {Case{"sideways-rl", "matrix(0 1 -1 0 50 20)"},
                        Case{"sideways-lr", "matrix(0 -1 1 0 50 20)"}}) {
    for (const std::string_view line : {"underline", "overline", "line-through"}) {
      SCOPED_TRACE(std::string(c.mode) + " " + std::string(line));
      const std::string rest = " font-size='20' fill='red' text-decoration='" + std::string(line) +
                               "' text-anchor='" + (c.mode == "sideways-lr" ? "end" : "start") +
                               "'>XX</text>";
      const std::string sideways =
          "<text x='50' y='20' writing-mode='" + std::string(c.mode) + "'" + rest;
      const std::string turned = "<text transform='" + std::string(c.matrix) + "'" + rest;
      editor::tests::CompareBitmapToBitmap(
          RenderDecorationScene(sideways), RenderDecorationScene(turned),
          "decoration_sideways_" + std::string(line), editor::tests::PixelmatchIdentityParams());
    }
  }
}

/// Every line of `sideways-*` text has the decoration of a horizontal line, turned with it. The
/// expected scene places each line in its own text, which also fixes the anchor and the indent.
TEST(TextDecorationStyle, SidewaysLinesTurnHorizontalDecorations) {
  struct Mode {
    std::string_view name;
    std::string_view position;
    std::string_view matrix;
  };
  // The 10px indent leaves room for two glyphs on the first line. A line start keeps all of the
  // indent, a line center half of it and a line end none.
  struct Anchor {
    std::string_view name;
    std::string_view firstLineX;
  };
  for (const Mode& mode : {Mode{"sideways-rl", "x='60' y='40'", "matrix(0 1 -1 0 60 40)"},
                           Mode{"sideways-lr", "x='40' y='60'", "matrix(0 -1 1 0 40 60)"}}) {
    for (const Anchor& anchor :
         {Anchor{"start", "10"}, Anchor{"middle", "5"}, Anchor{"end", "0"}}) {
      for (const std::string_view line : {"underline", "overline", "line-through"}) {
        const std::string name =
            std::string(mode.name) + "_" + std::string(anchor.name) + "_" + std::string(line);
        SCOPED_TRACE(name);
        const std::string shared = " font-size='20' fill='red' text-decoration='" +
                                   std::string(line) + "' text-anchor='" +
                                   std::string(anchor.name) + "'";
        const std::string sideways =
            "<text " + std::string(mode.position) + " writing-mode='" + std::string(mode.name) +
            "'" + shared +
            " style='inline-size:35px;text-indent:10px;line-height:30px;overflow-wrap:anywhere'>"
            "XXXXX</text>";
        const std::string turned = "<g transform='" + std::string(mode.matrix) + "'><text x='" +
                                   std::string(anchor.firstLineX) + "'" + shared +
                                   ">XX</text><text y='30'" + shared + ">XXX</text></g>";
        editor::tests::CompareBitmapToBitmap(
            RenderDecorationScene(sideways), RenderDecorationScene(turned),
            "decoration_lines_" + name, editor::tests::PixelmatchIdentityParams());
      }
    }
  }
}

/// CSS Text Decoration 3, section 2: an inline box with a decoration applies it "to all its
/// fragments", and the lines "are drawn across all text (including white space, letter spacing, and
/// word spacing) except spacing (white space, letter spacing, and word spacing) at the beginning
/// and end of a line". Five glyphs in a 35px wide area give a line from x=10 to x=40 and one from
/// x=10 to x=30, so each has a band of that length.
TEST(TextDecorationStyle, EveryWrappedLineIsDecoratedToItsEnd) {
  const auto wrappedText = [](std::string_view decoration) {
    return "<text x='10' y='40' font-size='20' fill='red' style='inline-size:35px;"
           "line-height:30px;overflow-wrap:anywhere;text-decoration:" +
           std::string(decoration) + ";text-decoration-thickness:2px'>XXXXX</text>";
  };
  std::string glyphs;
  for (const std::string_view position :
       {"x='10' y='38'", "x='20' y='38'", "x='30' y='38'", "x='10' y='68'", "x='20' y='68'"}) {
    glyphs += "<rect " + std::string(position) + " width='1' height='2' fill='red'/>";
  }
  {
    SCOPED_TRACE("Premise: the text has three glyphs on its first line and two on its second");
    editor::tests::CompareBitmapToBitmap(RenderDecorationScene(wrappedText("none")),
                                         RenderDecorationScene(glyphs), "decoration_wrapped_glyphs",
                                         editor::tests::PixelmatchIdentityParams());
  }

  struct Case {
    std::string_view line;
    int firstTop;
    int secondTop;
  };
  for (const Case& c :
       {Case{"underline", 41, 71}, Case{"overline", 23, 53}, Case{"line-through", 31, 61}}) {
    SCOPED_TRACE(c.line);
    const std::string bands = "<rect x='10' y='" + std::to_string(c.firstTop) +
                              "' width='30' height='2' fill='red'/><rect x='10' y='" +
                              std::to_string(c.secondTop) + "' width='20' height='2' fill='red'/>";
    editor::tests::CompareBitmapToBitmap(
        RenderDecorationScene(wrappedText(c.line)), RenderDecorationScene(bands + glyphs),
        "decoration_wrapped_" + std::string(c.line), editor::tests::PixelmatchIdentityParams());
  }
}

/// CSS Text Decoration 3, section 2, draws one line across all text of a line box, so the dashes
/// do not start again at each glyph. A 4px thickness gives 12px dashes, one every 20px.
TEST(TextDecorationStyle, DashesRunAcrossAWrappedLine) {
  const std::string glyphs =
      "<rect x='10' y='38' width='1' height='2' fill='red'/>"
      "<rect x='20' y='38' width='1' height='2' fill='red'/>"
      "<rect x='30' y='38' width='1' height='2' fill='red'/>"
      "<rect x='10' y='68' width='1' height='2' fill='red'/>"
      "<rect x='20' y='68' width='1' height='2' fill='red'/>";
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(
          "<text x='10' y='40' font-size='20' fill='red' style='inline-size:35px;line-height:30px;"
          "overflow-wrap:anywhere;text-decoration:underline dashed;"
          "text-decoration-thickness:4px'>XXXXX</text>"),
      RenderDecorationScene("<rect x='10' y='40' width='12' height='4' fill='red'/>"
                            "<rect x='30' y='40' width='10' height='4' fill='red'/>"
                            "<rect x='10' y='70' width='12' height='4' fill='red'/>" +
                            glyphs),
      "decoration_wrapped_dashed", editor::tests::PixelmatchIdentityParams());
}

/// Glyphs that a position list places where they stand anyway start text chunks without a gap.
/// Their decoration is the one of the same text without the list: the dashes go on, a stroke goes
/// around the whole line, and no seam shows between the glyphs.
TEST(TextDecorationStyle, DecorationContinuesAcrossTouchingTextChunks) {
  struct Case {
    std::string_view label;
    std::string_view withList;
    std::string_view withoutList;
    std::string_view content = "XXX";
  };
  constexpr std::string_view kHebrew = "&#x5d0;&#x5d1;&#x5d2;";
  constexpr Case kCases[] = {
      {"horizontal", "x='10 20 30' y='40'", "x='10' y='40'"},
      {"same baseline", "x='10' y='40 40 40'", "x='10' y='40'"},
      {"vertical", "writing-mode='vertical-rl' x='50' y='10.5 20.5 30.5'",
       "writing-mode='vertical-rl' x='50' y='10.5'"},
      {"right to left", "direction='rtl' x='40 30 20' y='40'", "direction='rtl' x='40' y='40'",
       kHebrew},
  };
  for (const Case& c : kCases) {
    for (const std::string_view decoration : {"underline", "underline dashed"}) {
      for (const std::string_view stroke : {"", "stroke='blue' stroke-width='1'"}) {
        SCOPED_TRACE(std::string(c.label) + " " + std::string(decoration) + " " +
                     std::string(stroke));
        const auto text = [&](std::string_view position) {
          return "<text " + std::string(position) + " font-size='20' fill='red' " +
                 std::string(stroke) + " style='text-decoration:" + std::string(decoration) +
                 ";text-decoration-thickness:4px'>" + std::string(c.content) + "</text>";
        };
        editor::tests::CompareBitmapToBitmap(
            RenderDecorationScene(text(c.withList)), RenderDecorationScene(text(c.withoutList)),
            "decoration_touching_chunks", editor::tests::PixelmatchIdentityParams());
      }
    }
  }
}

/// Position lists also space the letters or the words of a line. The gaps are 0.1em, as in tracked
/// text, and 0.3em, as between words without their space. One line goes through each text.
TEST(TextDecorationStyle, DecorationContinuesAcrossSmallGapsOfTextChunks) {
  for (const int step : {12, 16}) {
    SCOPED_TRACE(step);
    const std::string second = std::to_string(10 + step);
    const std::string third = std::to_string(10 + 2 * step);
    editor::tests::CompareBitmapToBitmap(
        RenderDecorationScene("<text x='10 " + second + " " + third +
                              "' y='40' font-size='20' fill='red' "
                              "style='text-decoration:underline;text-decoration-thickness:2px'>"
                              "XXX</text>"),
        RenderDecorationScene("<rect x='10' y='41' width='" + std::to_string(2 * step + 10) +
                              "' height='2' fill='red'/>"
                              "<rect x='10' y='38' width='1' height='2' fill='red'/><rect x='" +
                              second + "' y='38' width='1' height='2' fill='red'/><rect x='" +
                              third + "' y='38' width='1' height='2' fill='red'/>"),
        "decoration_spaced_chunks", editor::tests::PixelmatchIdentityParams());
  }
}

/// A decoration does not cross a wide gap between two text chunks. So chunks far from each other
/// look like texts of their own, whether or not another line follows.
TEST(TextDecorationStyle, DecorationEndsWithItsTextChunk) {
  struct Chunk {
    std::string_view position;
    std::string_view content;
  };
  struct Case {
    std::string_view label;
    std::string_view attributes;
    std::string_view content;
    std::vector<Chunk> chunks;
  };
  const std::vector<Case> cases = {
      {"two chunks", "x='10 60' y='40'", "XXX", {{"x='10' y='40'", "X"}, {"x='60' y='40'", "XX"}}},
      {"two chunks and a line",
       "x='10 60 10' y='40 40 80'",
       "XXX",
       {{"x='10' y='40'", "X"}, {"x='60' y='40'", "X"}, {"x='10' y='80'", "X"}}},
      {"right to left",
       "x='10 60' y='40'",
       "&#x5d0;&#x5d1;&#x5d2;",
       {{"x='10' y='40'", "&#x5d0;"}, {"x='60' y='40'", "&#x5d1;&#x5d2;"}}},
      {"vertical",
       "x='50' y='10 60' writing-mode='vertical-rl'",
       "XXX",
       {{"x='50' y='10' writing-mode='vertical-rl'", "X"},
        {"x='50' y='60' writing-mode='vertical-rl'", "XX"}}},
      {"vertical right to left",
       "x='50' y='10 60' writing-mode='vertical-rl'",
       "&#x5d0;&#x5d1;&#x5d2;",
       {{"x='50' y='10' writing-mode='vertical-rl'", "&#x5d0;"},
        {"x='50' y='60' writing-mode='vertical-rl'", "&#x5d1;&#x5d2;"}}},
  };
  for (const Case& c : cases) {
    for (const std::string_view decoration : {"underline", "line-through dashed"}) {
      SCOPED_TRACE(std::string(c.label) + " " + std::string(decoration));
      const auto text = [&](std::string_view attributes, std::string_view content) {
        return "<text " + std::string(attributes) +
               " font-size='20' fill='red' style='text-decoration:" + std::string(decoration) +
               ";text-decoration-thickness:2px'>" + std::string(content) + "</text>";
      };
      std::string expected;
      for (const Chunk& chunk : c.chunks) {
        expected += text(chunk.position, chunk.content);
      }
      editor::tests::CompareBitmapToBitmap(
          RenderDecorationScene(text(c.attributes, c.content)), RenderDecorationScene(expected),
          "decoration_text_chunks", editor::tests::PixelmatchIdentityParams());
    }
  }
}

/// Glyphs that `rotate` turns have a decoration each. The first one is the last of its line, so its
/// decoration must not depend on where the second line starts.
TEST(TextDecorationStyle, RotatedGlyphAtTheEndOfALineKeepsItsDecoration) {
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(
          "<text x='10 10' y='40 70' rotate='0 90' font-size='20' fill='red' "
          "style='text-decoration:underline;text-decoration-thickness:2px'>XX</text>"),
      RenderDecorationScene("<rect x='10' y='41' width='10' height='2' fill='red'/>"
                            "<rect x='10' y='38' width='1' height='2' fill='red'/>"
                            "<rect x='7' y='70' width='2' height='10' fill='red'/>"
                            "<rect x='10' y='70' width='2' height='1' fill='red'/>"),
      "decoration_rotated_line_end", editor::tests::PixelmatchIdentityParams());
}

/// Path data for a unit-radius dot: four cubic quarter-circles with the standard 0.5522847498
/// control distance. A `<circle>` element may use a backend's own circle primitive instead, so the
/// scene spells out the curve.
std::string DotPathData(double cx, double cy) {
  constexpr double k = 0.5522847498;
  char buffer[256];
  std::snprintf(buffer, sizeof(buffer),
                "M%.10g %.10g C%.10g %.10g %.10g %.10g %.10g %.10g "
                "C%.10g %.10g %.10g %.10g %.10g %.10g C%.10g %.10g %.10g %.10g %.10g %.10g "
                "C%.10g %.10g %.10g %.10g %.10g %.10g Z ",
                cx + 1, cy, cx + 1, cy + k, cx + k, cy + 1, cx, cy + 1, cx - k, cy + 1, cx - 1,
                cy + k, cx - 1, cy, cx - 1, cy - k, cx - k, cy - 1, cx, cy - 1, cx + k, cy - 1,
                cx + 1, cy - k, cx + 1, cy);
  return buffer;
}

TEST(TextDecorationStyle, DottedRepeatsRoundDotsEveryTwoThicknesses) {
  // One shape holds every dot of the line, as one decoration line is one painted shape.
  std::string dots = "<path fill='red' d='";
  for (const int cx : {11, 15, 19, 23, 27}) {
    dots += DotPathData(cx, 42);
  }
  dots += "'/>";
  editor::tests::CompareBitmapToBitmap(RenderDecorationScene(DecoratedText("underline dotted")),
                                       RenderDecorationScene(dots + std::string(kRedGlyphs)),
                                       "decoration_style_dotted",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(TextDecorationStyle, WavyFollowsWholeHalfWavesAcrossTheSegment) {
  // Five half-waves of 4px (the 20px run divided into the count nearest 2t), amplitude 2px,
  // forming a 2px band between the top and bottom wave edges.
  constexpr std::string_view kWave =
      "<path fill='red' d='M10 41 Q12 37 14 41 Q16 45 18 41 Q20 37 22 41 Q24 45 26 41 Q28 37 30 41 "
      "L30 43 Q28 39 26 43 Q24 47 22 43 Q20 39 18 43 Q16 47 14 43 Q12 39 10 43 Z'/>";
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(DecoratedText("underline wavy")),
      RenderDecorationScene(std::string(kWave) + std::string(kRedGlyphs)), "decoration_style_wavy",
      editor::tests::PixelmatchIdentityParams());
}

TEST(TextDecorationStyle, StyleAppliesPerOrigin) {
  // The span's dotted line-through does not restyle the ancestor's solid underline.
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(
          "<text x='10' y='40' font-size='20' fill='red' "
          "style='text-decoration:underline;text-decoration-thickness:2px'><tspan "
          "style='text-decoration:line-through "
          "dashed;text-decoration-thickness:2px'>XX</tspan></text>"),
      RenderDecorationScene("<rect x='10' y='41' width='20' height='2' fill='red'/>" +
                            std::string(kRedGlyphs) +
                            "<rect x='10' y='33' width='6' height='2' fill='red'/>"
                            "<rect x='20' y='33' width='6' height='2' fill='red'/>"),
      "decoration_style_per_origin", editor::tests::PixelmatchIdentityParams());
}

TEST(TextDecorationStyle, BidiDecorationFixtureShapesUnicodeScalarsOnce) {
  const auto actual = RenderDecorationScene("<text x='10' y='40' font-size='20'>א</text>");
  const auto expected = RenderDecorationScene("<rect x='10' y='38' width='1' height='2'/>");
  editor::tests::CompareBitmapToBitmap(actual, expected, "bidi_decoration_unicode_fixture",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(TextDecorationStyle, BidiDisjointSourceSpanDoesNotUnderlineAnotherPaintSpan) {
  const auto actual = RenderDecorationScene(
      "<text x='10' y='40' font-size='20'><tspan fill='red' "
      "style='text-decoration:underline;text-decoration-thickness:2px'>ab אב</tspan>"
      "<tspan fill='blue'>גד</tspan></text>");
  const auto expected = RenderDecorationScene(
      "<rect x='10' y='41' width='30' height='2' fill='red'/>"
      "<rect x='60' y='41' width='20' height='2' fill='red'/>"
      "<rect x='10' y='38' width='1' height='2' fill='red'/>"
      "<rect x='20' y='38' width='1' height='2' fill='red'/>"
      "<rect x='30' y='38' width='1' height='2' fill='red'/>"
      "<rect x='40' y='38' width='1' height='2' fill='blue'/>"
      "<rect x='50' y='38' width='1' height='2' fill='blue'/>"
      "<rect x='60' y='38' width='1' height='2' fill='red'/>"
      "<rect x='70' y='38' width='1' height='2' fill='red'/>");
  editor::tests::CompareBitmapToBitmap(actual, expected, "bidi_disjoint_underline",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(TextDecorationStyle, BidiContiguousSourceSpanKeepsOneContinuousUnderline) {
  const auto actual = RenderDecorationScene(
      "<text x='10' y='40' font-size='20' fill='red' "
      "style='text-decoration:underline;text-decoration-thickness:2px'>ab אבגד</text>");
  const auto expected = RenderDecorationScene(
      "<rect x='10' y='41' width='70' height='2' fill='red'/>"
      "<rect x='10' y='38' width='1' height='2' fill='red'/>"
      "<rect x='20' y='38' width='1' height='2' fill='red'/>"
      "<rect x='30' y='38' width='1' height='2' fill='red'/>"
      "<rect x='40' y='38' width='1' height='2' fill='red'/>"
      "<rect x='50' y='38' width='1' height='2' fill='red'/>"
      "<rect x='60' y='38' width='1' height='2' fill='red'/>"
      "<rect x='70' y='38' width='1' height='2' fill='red'/>");
  editor::tests::CompareBitmapToBitmap(actual, expected, "bidi_contiguous_underline",
                                       editor::tests::PixelmatchIdentityParams());
}

/// Emit one origin's underline for a single-glyph run and return the emitted paths' point counts.
std::vector<std::size_t> EmitUnderline(TextDecorationStyle style, double x, double advance,
                                       double thickness,
                                       const Transform2d& deviceFromLocal = Transform2d()) {
  auto document = DecorationDocument("");
  const auto& engine = document.registry().ctx().get<TextEngine>();
  TextRun run;
  TextGlyph glyph;
  glyph.glyphIndex = 3;
  glyph.xPosition = x;
  glyph.xAdvance = advance;
  run.glyphs.push_back(glyph);
  components::TextDecorationOrigin origin;
  origin.lines = TextDecoration::Underline;
  origin.style = style;
  origin.thickness = {TextDecorationThickness::Kind::Length, Lengthd(thickness)};
  std::size_t remaining = Path::kMaximumGeometryQueryWork;
  std::vector<std::size_t> points;
  EmitTextDecorationPaths(run, origin, origin.lines, 1, 20, engine, deviceFromLocal, remaining,
                          [&](const Path& path) { points.push_back(path.points().size()); });
  return points;
}

TEST(TextDecorationStyle, StraightSegmentsRespectTheExactSharedAllowance) {
  auto document = DecorationDocument("");
  const auto& engine = document.registry().ctx().get<TextEngine>();
  TextRun run;
  for (int index = 0; index < 2; ++index) {
    TextGlyph glyph;
    glyph.glyphIndex = 3;
    glyph.xPosition = index * 10;
    glyph.yPosition = index;
    glyph.xAdvance = 10;
    run.glyphs.push_back(glyph);
  }
  components::TextDecorationOrigin origin;
  origin.lines = TextDecoration::Underline;
  origin.style = TextDecorationStyle::Solid;
  origin.thickness = {TextDecorationThickness::Kind::Length, Lengthd(2)};
  for (const std::size_t allowance : {15u, 16u}) {
    SCOPED_TRACE(allowance);
    std::size_t remaining = allowance;
    std::vector<std::size_t> points;
    EmitTextDecorationPaths(run, origin, origin.lines, 1, 20, engine, Transform2d(), remaining,
                            [&](const Path& path) { points.push_back(path.points().size()); });
    EXPECT_EQ(remaining, 0u);
    if (allowance == 16) {
      EXPECT_THAT(points, testing::ElementsAre(8u));
    } else {
      EXPECT_THAT(points, testing::IsEmpty());
    }
  }
}

TEST(TextDecorationStyle, DashesCoverAnExactMultipleOfThePeriod) {
  // 20 units at a 2 unit thickness is exactly two 10 unit periods: two dashes, four points each.
  EXPECT_THAT(EmitUnderline(TextDecorationStyle::Dashed, 10, 20, 2), testing::ElementsAre(8u));
}

TEST(TextDecorationStyle, DashesTerminateWhereThePeriodIsBelowCoordinatePrecision) {
  // Near 1e20 adjacent doubles are 16384 apart, so adding the 8 unit dash period to a position
  // cannot advance it. Element counts come from the segment length (16384 / 3.2 = 5120 dots or
  // half-waves); every dash collapses to zero width and is rejected.
  EXPECT_THAT(EmitUnderline(TextDecorationStyle::Dashed, 1e20, 16384, 1.6), testing::IsEmpty());
  EXPECT_THAT(EmitUnderline(TextDecorationStyle::Dotted, 1e20, 16384, 1.6),
              testing::ElementsAre(13u * 5120u));
  EXPECT_THAT(EmitUnderline(TextDecorationStyle::Wavy, 1e20, 16384, 1.6),
              testing::ElementsAre(2u + 4u * 5120u));
}

TEST(TextDecorationStyle, LongThinStyledLinesStillDraw) {
  // Ten thousand dots on one baseline: bounded by the per-draw work allowance, not dropped.
  EXPECT_THAT(EmitUnderline(TextDecorationStyle::Dotted, 0, 20000, 1),
              testing::ElementsAre(13u * 10000u));
  EXPECT_THAT(EmitUnderline(TextDecorationStyle::Wavy, 0, 20000, 1),
              testing::ElementsAre(2u + 4u * 10000u));
}

TEST(TextDecorationStyle, SingularTransformsSuppressEveryStyle) {
  Transform2d singular;
  singular.data[0] = singular.data[1] = singular.data[2] = singular.data[3] = 0;
  for (const auto style :
       {TextDecorationStyle::Solid, TextDecorationStyle::Double, TextDecorationStyle::Dotted,
        TextDecorationStyle::Dashed, TextDecorationStyle::Wavy}) {
    SCOPED_TRACE(testing::PrintToString(style));
    EXPECT_THAT(EmitUnderline(style, 10, 20, 0, singular), testing::IsEmpty());
  }
}

TEST(TextDecorationStyle, DecorationWorkIsSharedAcrossTheFrame) {
  // Five offscreen texts each ask for a 1,800,002 point wavy line: 45 glyphs of 10 units at a
  // 0.0005 unit thickness, scaled 4000x so the one device pixel minimum does not widen it. That
  // exceeds the per-draw allowance, so each is refused before any geometry is built and spends the
  // rest of that draw's allowance. Four such refusals use up the frame's 4 Mi work units, so the
  // visible underline drawn after them gets no allowance, although no geometry was ever drawn.
  std::string scene = "<g transform='scale(4000)'>";
  for (int i = 0; i < 5; ++i) {
    scene +=
        "<text x='-1000' y='-1000' font-size='20' fill='red' style='text-decoration:"
        "underline wavy;text-decoration-thickness:0.0005px'>" +
        std::string(45, 'X') + "</text>";
  }
  scene += "</g>";
  editor::tests::CompareBitmapToBitmap(RenderDecorationScene(scene + DecoratedText("underline")),
                                       RenderDecorationScene(std::string(kRedGlyphs)),
                                       "decoration_frame_allowance",
                                       editor::tests::PixelmatchIdentityParams());
  // Control: without the offscreen texts, the same underline draws.
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(DecoratedText("underline")),
      RenderDecorationScene("<rect x='10' y='41' width='20' height='2' fill='red'/>" +
                            std::string(kRedGlyphs)),
      "decoration_frame_allowance_control", editor::tests::PixelmatchIdentityParams());
}

TEST(TextDecorationColor, ReplacesTheDeclaringFill) {
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(DecoratedText("underline blue")),
      RenderDecorationScene("<rect x='10' y='41' width='20' height='2' fill='blue'/>" +
                            std::string(kRedGlyphs)),
      "decoration_color_fill", editor::tests::PixelmatchIdentityParams());
}

TEST(TextDecorationColor, PaintsEvenWhenTheDeclaringFillIsNone) {
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(
          "<text x='10' y='40' font-size='20' fill='none' style='text-decoration:underline blue;"
          "text-decoration-thickness:2px'>XX</text>"),
      RenderDecorationScene("<rect x='10' y='41' width='20' height='2' fill='blue'/>"),
      "decoration_color_fill_none", editor::tests::PixelmatchIdentityParams());
}

TEST(TextDecorationColor, KeepsTheDeclaringStroke) {
  constexpr std::string_view kStroke = "stroke='lime' stroke-width='1'";
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(DecoratedText("underline blue", kStroke)),
      RenderDecorationScene(
          "<rect x='10' y='41' width='20' height='2' fill='blue' " + std::string(kStroke) +
          "/><rect x='10' y='38' width='1' height='2' fill='red' " + std::string(kStroke) +
          "/><rect x='20' y='38' width='1' height='2' fill='red' " + std::string(kStroke) + "/>"),
      "decoration_color_stroke", editor::tests::PixelmatchIdentityParams());
}

TEST(TextDecorationColor, CurrentColorUsesTheDeclaringElementColor) {
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(
          "<text x='10' y='40' font-size='20' fill='red' color='green'><tspan color='blue' "
          "style='text-decoration:underline;text-decoration-color:currentcolor;"
          "text-decoration-thickness:2px'>XX</tspan></text>"),
      RenderDecorationScene("<rect x='10' y='41' width='20' height='2' fill='blue'/>" +
                            std::string(kRedGlyphs)),
      "decoration_color_currentcolor", editor::tests::PixelmatchIdentityParams());
}

TEST(TextDecorationColor, UnsetKeepsTheSvgFillRule) {
  // Without text-decoration-color, SVG 2 section 11.11 paints the decoration with the declaring
  // element's fill, not the span's.
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(
          "<text x='10' y='40' font-size='20' fill='green' style='text-decoration:underline;"
          "text-decoration-thickness:2px'><tspan fill='red'>XX</tspan></text>"),
      RenderDecorationScene("<rect x='10' y='41' width='20' height='2' fill='green'/>" +
                            std::string(kRedGlyphs)),
      "decoration_color_unset", editor::tests::PixelmatchIdentityParams());
}

}  // namespace
}  // namespace donner::svg
