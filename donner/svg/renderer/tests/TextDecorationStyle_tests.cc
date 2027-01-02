/// @file
/// `text-decoration-style` geometry and `text-decoration-color` paint, compared exactly against
/// independently authored scenes. The proportions follow the documented Donner rules on
/// \ref donner::svg::TextDecorationStyle.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/Utf8.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/components/text/ComputedTextComponent.h"
#include "donner/svg/renderer/PlacedTextGeometry.h"
#include "donner/svg/renderer/tests/DecorationTestScene.h"
#include "donner/svg/renderer/tests/ImageComparisonTestFixture.h"
#include "donner/svg/resources/FontManager.h"
#include "donner/svg/tests/ParserTestUtils.h"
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

/// CSS Text Decoration 4, section 2.1: the lines of errors disregard the other properties of
/// decorations, and the paint of the text. They often are a red and a green wavy underline.
TEST(TextDecorationStyle, LinesOfErrorsAreWavyUnderlines) {
  struct Case {
    std::string_view line;
    std::string_view color;
  };
  for (const Case& c : {Case{"spelling-error", "red"}, Case{"grammar-error", "green"}}) {
    SCOPED_TRACE(c.line);
    const auto text = [](std::string_view paint, std::string_view style) {
      return "<text x='10' y='40' font-size='20' " + std::string(paint) + " style='" +
             std::string(style) + "'>XX</text>";
    };
    constexpr std::string_view kPaint =
        "fill='blue' fill-opacity='0.5' stroke='blue' stroke-width='3' paint-order='stroke'";
    editor::tests::CompareBitmapToBitmap(
        RenderDecorationScene(
            text(kPaint, "text-decoration-line:" + std::string(c.line) +
                             ";text-decoration-style:dotted;text-decoration-color:yellow;"
                             "text-decoration-thickness:6px;text-underline-offset:10px;"
                             "text-underline-position:under")),
        RenderDecorationScene(
            text("fill='none'", "text-decoration:underline wavy " + std::string(c.color)) +
            text(kPaint, "")),
        "decoration_" + std::string(c.line), editor::tests::PixelmatchIdentityParams());
  }
}

/// A scene with a green rectangle in a mask of a white rectangle and \p text. The gradient `t0` has
/// \p templates templates.
std::string SceneWithMaskOfText(std::string_view text, int templates) {
  std::string gradients;
  for (int i = 0; i <= templates; ++i) {
    gradients += "<linearGradient id='t" + std::to_string(i) + "'" +
                 (i < templates ? " href='#t" + std::to_string(i + 1) + "'" : std::string()) +
                 "><stop stop-color='white'/></linearGradient>";
  }
  return gradients +
         "<mask id='m' maskUnits='userSpaceOnUse' x='0' y='0' width='100' height='100'>"
         "<rect width='100' height='100' fill='white'/>" +
         std::string(text) + "</mask><rect width='100' height='100' fill='green' mask='url(#m)'/>";
}

/// The line of an error has its own color in a mask, too. If the element that declares the line
/// names a gradient that lost a template to a limit, the mask lacks something and hides its
/// content, although the line does not show the gradient.
TEST(TextDecorationStyle, LinesOfErrorsInAMask) {
  struct Case {
    std::string_view line;
    std::string_view color;
  };
  const auto text = [](std::string_view attributes) {
    return "<text x='10' y='40' font-size='20'><tspan " + std::string(attributes) +
           "><tspan fill='white'>XX</tspan></tspan></text>";
  };
  for (const Case& c : {Case{"spelling-error", "red"}, Case{"grammar-error", "green"}}) {
    SCOPED_TRACE(c.line);
    const std::string textWithError =
        text("fill='url(#t0)' style='text-decoration-line:" + std::string(c.line) + "'");
    editor::tests::CompareBitmapToBitmap(
        RenderDecorationScene(SceneWithMaskOfText(textWithError, /*templates=*/1)),
        RenderDecorationScene(SceneWithMaskOfText(
            text("style='text-decoration:underline wavy " + std::string(c.color) + "'"),
            /*templates=*/0)),
        "mask_with_" + std::string(c.line), editor::tests::PixelmatchIdentityParams());
    // A gradient can use 64 templates.
    editor::tests::CompareBitmapToBitmap(
        RenderDecorationScene(SceneWithMaskOfText(textWithError, /*templates=*/70)),
        RenderDecorationScene(""), "mask_with_refused_gradient_and_" + std::string(c.line),
        editor::tests::PixelmatchIdentityParams());
  }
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
       {Case{"underline", 41, 71}, Case{"overline", 23, 53}, Case{"line-through", 33, 63}}) {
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
    const bool refused =
        EmitTextDecorationPaths(run, origin, origin.lines, 1, 20, engine, Transform2d(), remaining,
                                [&](const Path& path) { points.push_back(path.points().size()); });
    EXPECT_EQ(remaining, 0u);
    EXPECT_THAT(refused, testing::Eq(allowance == 15));
    if (allowance == 16) {
      EXPECT_THAT(points, testing::ElementsAre(8u));
    } else {
      EXPECT_THAT(points, testing::IsEmpty());
    }
  }
}

TEST(TextDecorationStyle, RotatedSegmentsTellWhenTheAllowanceRefusesOne) {
  auto document = DecorationDocument("");
  const auto& engine = document.registry().ctx().get<TextEngine>();
  TextRun run;
  for (int index = 0; index < 2; ++index) {
    TextGlyph glyph;
    glyph.glyphIndex = 3;
    glyph.xPosition = index * 10;
    glyph.xAdvance = 10;
    glyph.rotateDegrees = 45;
    run.glyphs.push_back(glyph);
  }
  components::TextDecorationOrigin origin;
  origin.lines = TextDecoration::Underline;
  origin.style = TextDecorationStyle::Solid;
  origin.thickness = {TextDecorationThickness::Kind::Length, Lengthd(2)};
  // Each glyph needs 4 units and the 4 points of its rectangle.
  for (const std::size_t allowance : {15u, 16u}) {
    SCOPED_TRACE(allowance);
    std::size_t remaining = allowance;
    std::size_t segments = 0;
    const bool refused =
        EmitTextDecorationPaths(run, origin, origin.lines, 1, 20, engine, Transform2d(), remaining,
                                [&](const Path&) { ++segments; });
    EXPECT_THAT(segments, testing::Eq(allowance == 15 ? 1u : 2u));
    EXPECT_THAT(refused, testing::Eq(allowance == 15));
  }
}

/// The points of the lines of the element \p selector of \p document, which has been drawn. One
/// list for each path that the lines draw.
std::vector<std::vector<Vector2d>> LinePointsOfElement(SVGDocument& document,
                                                       std::string_view selector,
                                                       TextDecoration line,
                                                       TextDecorationStyle style,
                                                       double thickness) {
  const auto& engine = document.registry().ctx().get<TextEngine>();
  components::TextDecorationOrigin origin;
  origin.lines = line;
  origin.style = style;
  origin.thickness = {TextDecorationThickness::Kind::Length, Lengthd(thickness)};
  std::size_t remaining = Path::kMaximumGeometryQueryWork;
  std::vector<std::vector<Vector2d>> points;
  for (const TextRun& run : engine
                                .ensureComputedTextGeometryComponent(
                                    document.querySelector(selector)->unsafeEntityHandle())
                                .runs) {
    EmitTextDecorationPaths(
        run, origin, origin.lines, 1, 20, engine, Transform2d(), remaining,
        [&](const Path& path) { points.emplace_back(path.points().begin(), path.points().end()); });
  }
  return points;
}

/// The points of the lines of the `<text>` in \p document, one list for each path that they draw.
std::vector<std::vector<Vector2d>> LinePoints(SVGDocument document, TextDecoration line,
                                              TextDecorationStyle style, double thickness = 2) {
  (void)RenderDocumentWithBackend(document, ActiveRendererBackend());
  return LinePointsOfElement(document, "text", line, style, thickness);
}

/// The same with the test font.
std::vector<std::vector<Vector2d>> LinePoints(std::string_view body, TextDecoration line,
                                              TextDecorationStyle style, double thickness = 2) {
  return LinePoints(DecorationDocument(body), line, style, thickness);
}

/// The path element `#line` from the origin, 200 units long, at an angle of \p degrees.
std::string SlopedPath(double degrees) {
  const Vector2d end =
      Transform2d::Rotate(degrees * MathConstants<double>::kDegToRad).transformVector({200, 0});
  std::ostringstream path;
  path << std::setprecision(17) << "<path id='line' d='M0 0L" << end.x << " " << end.y << "'/>";
  return path.str();
}

/// On a straight path, a line is the line of the same text without a path, turned. So it has no
/// gaps and is as long as the text.
TEST(TextDecorationStyle, LineOnASlopedPathIsTheTurnedLineOfTheText) {
  struct Case {
    std::string_view label;
    std::string_view attributes;
    std::string_view content;
  };
  constexpr Case kCases[] = {
      {"letters", "", "XXXX"},
      {"letter_spacing", "letter-spacing='6'", "XXXX"},
      {"negative_letter_spacing", "letter-spacing='-3'", "XXXX"},
      {"space_at_the_end", "style='white-space:pre'", "XX "},
      {"dx", "dx='0 7 0 -3'", "XXXX"},
      {"dy", "dy='0 0 5'", "XXXX"},
      {"two_spans", "", "XX<tspan>XX</tspan>"},
      {"right_to_left", "", "&#x5d0;&#x5d1;&#x5d2;"},
      {"right_to_left_letter_spacing", "letter-spacing='6'", "&#x5d0;&#x5d1;&#x5d2;"},
      {"both_directions", "", "XX&#x5d0;&#x5d1;X"},
      {"both_directions_letter_spacing", "letter-spacing='6'", "XX&#x5d0;&#x5d1;X"},
      {"parts_of_a_span_apart", "",
       "<tspan>XX &#x5d0;&#x5d1;</tspan><tspan>&#x5d2;&#x5d3;</tspan>"},
  };
  // Drawing takes most of the time, and it does not depend on the line. So each document has the
  // texts of all cases.
  const auto drawnTexts = [&](std::string_view start, std::string_view before,
                              std::string_view after) {
    std::string body(start);
    for (const Case& c : kCases) {
      body += "<text id='" + std::string(c.label) + "' font-size='20' " +
              std::string(c.attributes) + ">" + std::string(before) + std::string(c.content) +
              std::string(after) + "</text>";
    }
    auto document = DecorationDocument(body);
    (void)RenderDocumentWithBackend(document, ActiveRendererBackend());
    return document;
  };
  const auto allPoints = [](SVGDocument& document, const Case& c, TextDecoration line,
                            TextDecorationStyle style) {
    // With this thickness, no text here ends where a dash or a wave begins. There, rounding decides
    // if a dash of no length follows.
    constexpr double kThickness = 1.9;
    // The number of paths is not compared, because text without a path puts separate lines in one.
    std::vector<Vector2d> points;
    for (const std::vector<Vector2d>& path :
         LinePointsOfElement(document, "#" + std::string(c.label), line, style, kThickness)) {
      points.insert(points.end(), path.begin(), path.end());
    }
    return points;
  };

  auto flatDocument = drawnTexts("", "", "");
  for (const double degrees : {0.0, 20.0, 45.0, 90.0, 135.0, 180.0, -60.0}) {
    auto slopedDocument = drawnTexts(SlopedPath(degrees), "<textPath href='#line'>", "</textPath>");
    const Transform2d turn = Transform2d::Rotate(degrees * MathConstants<double>::kDegToRad);
    for (const Case& c : kCases) {
      for (const TextDecoration line :
           {TextDecoration::Underline, TextDecoration::Overline, TextDecoration::LineThrough}) {
        for (const TextDecorationStyle style :
             {TextDecorationStyle::Solid, TextDecorationStyle::Dashed, TextDecorationStyle::Wavy}) {
          SCOPED_TRACE(testing::Message()
                       << c.label << ", line " << static_cast<int>(line) << ", style "
                       << static_cast<int>(style) << ", " << degrees << " degrees");
          const auto flat = allPoints(flatDocument, c, line, style);
          ASSERT_THAT(flat, testing::Not(testing::IsEmpty()));
          const auto sloped = allPoints(slopedDocument, c, line, style);
          ASSERT_THAT(sloped, testing::SizeIs(flat.size()));
          for (std::size_t i = 0; i < flat.size(); ++i) {
            EXPECT_THAT((sloped[i] - turn.transformPosition(flat[i])).length(), testing::Lt(1e-4))
                << "point " << i;
          }
        }
      }
    }
  }
}

/// On a curve, each glyph has a piece of the line that is as long as its advance and the spacing
/// up to the next glyph.
TEST(TextDecorationStyle, LineOnACurveCoversTheSpacing) {
  struct Case {
    int letterSpacing;
    std::vector<double> lengths;
  };
  for (const Case& c : {Case{0, {10, 10, 10, 10}}, Case{4, {14, 14, 14, 10}}}) {
    SCOPED_TRACE(c.letterSpacing);
    const auto points = LinePoints(
        "<path id='arc' d='M10 60A40 40 0 0 1 90 60'/><text font-size='20' letter-spacing='" +
            std::to_string(c.letterSpacing) + "'><textPath href='#arc'>XXXX</textPath></text>",
        TextDecoration::Underline, TextDecorationStyle::Solid);
    std::vector<double> lengths;
    for (const std::vector<Vector2d>& piece : points) {
      ASSERT_THAT(piece, testing::SizeIs(testing::Ge(2u)));
      lengths.push_back((piece[1] - piece[0]).length());
    }
    EXPECT_THAT(lengths, testing::Pointwise(testing::DoubleNear(1e-4), c.lengths));
  }
}

/// All characters are equally wide. So on a curve, the line of right-to-left and mixed text is the
/// line of left-to-right text: it covers the spacing from the first to the last glyph.
TEST(TextDecorationStyle, LineOfRightToLeftTextOnACurveCoversTheSpacing) {
  struct Case {
    std::string_view label;
    std::string_view content;
  };
  constexpr Case kCases[] = {
      {"right_to_left", "&#x5d0;&#x5d1;&#x5d2;&#x5d3;"},
      {"right_to_left_first", "&#x5d0;&#x5d1;XX"},
      {"right_to_left_last", "XX&#x5d0;&#x5d1;"},
      {"right_to_left_in_the_middle", "X&#x5d0;&#x5d1;X"},
  };
  for (const int letterSpacing : {0, 4, -3}) {
    for (const TextDecoration line :
         {TextDecoration::Underline, TextDecoration::Overline, TextDecoration::LineThrough}) {
      const auto points = [&](std::string_view content) {
        return LinePoints(
            "<path id='arc' d='M10 60A40 40 0 0 1 90 60'/><text font-size='20' letter-spacing='" +
                std::to_string(letterSpacing) + "'><textPath href='#arc'>" + std::string(content) +
                "</textPath></text>",
            line, TextDecorationStyle::Solid);
      };
      const auto expected = points("XXXX");
      ASSERT_THAT(expected, testing::SizeIs(4));
      for (const Case& c : kCases) {
        SCOPED_TRACE(testing::Message() << c.label << ", line " << static_cast<int>(line)
                                        << ", letter spacing " << letterSpacing);
        const auto actual = points(c.content);
        ASSERT_THAT(actual, testing::SizeIs(expected.size()));
        for (std::size_t i = 0; i < expected.size(); ++i) {
          ASSERT_THAT(actual[i], testing::SizeIs(expected[i].size())) << "glyph " << i;
          for (std::size_t j = 0; j < expected[i].size(); ++j) {
            EXPECT_THAT((actual[i][j] - expected[i][j]).length(), testing::Lt(1e-4))
                << "glyph " << i << ", point " << j;
          }
        }
      }
    }
  }
}

/// The lines that the first run of a text emits, and what is left of the work allowance.
struct EmittedLines {
  std::vector<std::vector<Vector2d>> parts;  ///< Points of each path.
  std::size_t remaining = 0;                 ///< Allowance that is left.
  bool refused = false;                      ///< Whether the allowance refused a part.
};

/// Emits the solid \p line of the text in \p body, as if the font had no glyph for the characters
/// at the indices \p missing.
EmittedLines EmitWithoutGlyphs(std::string_view body, const std::vector<std::size_t>& missing,
                               TextDecoration line = TextDecoration::Underline,
                               std::size_t allowance = Path::kMaximumGeometryQueryWork) {
  auto document = DecorationDocument(body);
  (void)RenderDocumentWithBackend(document, ActiveRendererBackend());
  const auto& engine = document.registry().ctx().get<TextEngine>();
  const auto& runs =
      engine
          .ensureComputedTextGeometryComponent(document.querySelector("text")->unsafeEntityHandle())
          .runs;
  const auto first = std::find_if(runs.begin(), runs.end(),
                                  [](const TextRun& run) { return !run.glyphs.empty(); });
  EmittedLines result;
  if (first == runs.end()) {
    ADD_FAILURE() << "the text has no glyphs";
    return result;
  }
  TextRun run = *first;
  for (const std::size_t index : missing) {
    run.glyphs.at(index).glyphIndex = 0;
  }
  components::TextDecorationOrigin origin;
  origin.lines = line;
  origin.thickness = {TextDecorationThickness::Kind::Length, Lengthd(2)};
  result.remaining = allowance;
  result.refused = EmitTextDecorationPaths(run, origin, origin.lines, 1, 20, engine, Transform2d(),
                                           result.remaining, [&](const Path& path) {
                                             result.parts.emplace_back(path.points().begin(),
                                                                       path.points().end());
                                           });
  return result;
}

/// Text on an arc that is about 126 units long.
std::string TextOnAnArc(std::string_view attributes, std::string_view content) {
  return "<path id='arc' d='M10 60A40 40 0 0 1 90 60'/><text font-size='20' " +
         std::string(attributes) + "><textPath href='#arc'>" + std::string(content) +
         "</textPath></text>";
}

/// On a curve, the line goes on over a character between two glyphs that the font has no glyph for,
/// as in text without a path. So the line is the same as if the font had the glyph.
TEST(TextDecorationStyle, LineOnACurveCoversCharactersWithoutAGlyph) {
  for (const std::string_view content : {"XXXX", "&#x5d0;&#x5d1;&#x5d2;&#x5d3;"}) {
    for (const int letterSpacing : {0, 4, -3}) {
      const std::string body =
          TextOnAnArc("letter-spacing='" + std::to_string(letterSpacing) + "'", content);
      for (const TextDecoration line :
           {TextDecoration::Underline, TextDecoration::Overline, TextDecoration::LineThrough}) {
        const auto expected = EmitWithoutGlyphs(body, {}, line).parts;
        ASSERT_THAT(expected, testing::SizeIs(4));
        for (const std::vector<std::size_t>& missing :
             {std::vector<std::size_t>{1}, std::vector<std::size_t>{2},
              std::vector<std::size_t>{1, 2}}) {
          SCOPED_TRACE(testing::Message() << content << ", letter spacing " << letterSpacing
                                          << ", line " << static_cast<int>(line) << ", missing "
                                          << testing::PrintToString(missing));
          const auto actual = EmitWithoutGlyphs(body, missing, line).parts;
          ASSERT_THAT(actual, testing::SizeIs(expected.size()));
          for (std::size_t i = 0; i < expected.size(); ++i) {
            ASSERT_THAT(actual[i], testing::SizeIs(expected[i].size())) << "part " << i;
            for (std::size_t j = 0; j < expected[i].size(); ++j) {
              EXPECT_THAT((actual[i][j] - expected[i][j]).length(), testing::Lt(1e-6))
                  << "part " << i << ", point " << j;
            }
          }
        }
      }
    }
  }
}

/// Characters that have no part of the line: the ones without a glyph at the start and the end of
/// the text, as in text without a path, the ones that do not fit on the path, and the ones without
/// a glyph that `rotate` turns.
TEST(TextDecorationStyle, LineOnACurveLeavesOutOtherCharactersWithoutAGlyph) {
  struct Case {
    std::string_view label;
    std::string_view attributes;
    std::vector<std::size_t> missing;
    std::size_t parts;
  };
  const std::vector<Case> cases = {
      {"at_the_start", "", {0}, 3},
      {"at_the_end", "", {3}, 3},
      {"at_both_ends", "", {0, 3}, 2},
      {"all", "", {0, 1, 2, 3}, 0},
      // The second character is 130 units from the start, and the third is beside the first again.
      {"does_not_fit_on_the_path", "dx='0 120 -120'", {}, 3},
      {"turned", "rotate='30'", {1}, 3},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.label);
    EXPECT_THAT(EmitWithoutGlyphs(TextOnAnArc(c.attributes, "XXXX"), c.missing).parts,
                testing::SizeIs(c.parts));
  }
}

/// The part of a character without a glyph is charged to the work allowance before it is built.
TEST(TextDecorationStyle, LineOfACharacterWithoutAGlyphCountsForTheAllowance) {
  const std::string body = TextOnAnArc("", "XXXX");
  constexpr std::size_t kAllowance = Path::kMaximumGeometryQueryWork;
  const auto all = EmitWithoutGlyphs(body, {1});
  ASSERT_THAT(all.parts, testing::SizeIs(4));
  EXPECT_THAT(all.refused, testing::IsFalse());
  const std::size_t work = kAllowance - all.remaining;

  const auto exact = EmitWithoutGlyphs(body, {1}, TextDecoration::Underline, work);
  EXPECT_THAT(exact.parts, testing::SizeIs(4));
  EXPECT_THAT(exact.refused, testing::IsFalse());
  EXPECT_THAT(exact.remaining, testing::Eq(0u));

  const auto tooMuch = EmitWithoutGlyphs(body, {1}, TextDecoration::Underline, work - 1);
  EXPECT_THAT(tooMuch.parts, testing::SizeIs(3));
  EXPECT_THAT(tooMuch.refused, testing::IsTrue());
  EXPECT_THAT(tooMuch.remaining, testing::Eq(0u));
}

/// A glyph that `rotate` turns on a path turns its part of the line with it. The part ends at the
/// advance, or at the x coordinate of the next glyph if that is less, as in text without a path.
TEST(TextDecorationStyle, RotatedGlyphOnAPathTurnsItsPartOfTheLine) {
  constexpr double kAdvance = 10;
  constexpr int kGlyphs = 4;
  for (const int letterSpacing : {0, 6}) {
    for (const double rotate : {30.0, 90.0, 180.0}) {
      for (const double degrees : {0.0, 20.0, 45.0, 135.0, -60.0}) {
        SCOPED_TRACE(testing::Message() << "rotate " << rotate << " on a path at " << degrees
                                        << " degrees, letter spacing " << letterSpacing);
        std::ostringstream text;
        text << SlopedPath(degrees) << "<text font-size='20' rotate='" << rotate
             << "' letter-spacing='" << letterSpacing
             << "'><textPath href='#line'>XXXX</textPath></text>";
        const auto points =
            LinePoints(text.str(), TextDecoration::Underline, TextDecorationStyle::Solid);
        ASSERT_THAT(points, testing::SizeIs(kGlyphs));
        const double toRadians = MathConstants<double>::kDegToRad;
        const Vector2d step =
            Transform2d::Rotate(degrees * toRadians).transformVector({kAdvance + letterSpacing, 0});
        const Transform2d turn = Transform2d::Rotate((degrees + rotate) * toRadians);
        for (int i = 0; i < kGlyphs; ++i) {
          const bool nextIsNearer = i + 1 < kGlyphs && step.x > 0;
          const double length = nextIsNearer ? std::min(kAdvance, step.x) : kAdvance;
          const std::array<Vector2d, 4> expected = {Vector2d(0, 1), Vector2d(length, 1),
                                                    Vector2d(length, 3), Vector2d(0, 3)};
          ASSERT_THAT(points[i], testing::SizeIs(expected.size()));
          for (std::size_t j = 0; j < expected.size(); ++j) {
            EXPECT_THAT(
                (points[i][j] - step * static_cast<double>(i) - turn.transformVector(expected[j]))
                    .length(),
                testing::Lt(1e-4))
                << "glyph " << i << ", point " << j;
          }
        }
      }
    }
  }
}

/// Glyphs beside a turned glyph keep a line without gaps.
TEST(TextDecorationStyle, LineBesideARotatedGlyphOnASlopedPathHasNoGaps) {
  const auto points = LinePoints(SlopedPath(45) +
                                     "<text font-size='20' rotate='0 30 0' letter-spacing='2'>"
                                     "<textPath href='#line'>XXXX</textPath></text>",
                                 TextDecoration::Underline, TextDecorationStyle::Solid);
  std::vector<double> lengths;
  for (const std::vector<Vector2d>& piece : points) {
    ASSERT_THAT(piece, testing::SizeIs(4));
    lengths.push_back((piece[1] - piece[0]).length());
  }
  // The turned glyph ends 12 cos 45 units after its start, and the last two share a line.
  EXPECT_THAT(lengths, testing::ElementsAre(testing::DoubleNear(12, 1e-4),
                                            testing::DoubleNear(8.485281374, 1e-4),
                                            testing::DoubleNear(22, 1e-4)));
}

/// Start and end of each part of a solid line along the text, in the order of the text.
using LineParts = std::vector<std::pair<double, double>>;

/// Splits the points of solid lines, which are rectangles, into parts.
/// @param paths Points of each path. @param degrees Angle of the text.
LineParts PartsAlongText(const std::vector<std::vector<Vector2d>>& paths, double degrees = 0) {
  const Transform2d textFromLocal =
      Transform2d::Rotate(-degrees * MathConstants<double>::kDegToRad);
  LineParts parts;
  for (const std::vector<Vector2d>& path : paths) {
    for (std::size_t i = 0; i + 3 < path.size(); i += 4) {
      parts.emplace_back(textFromLocal.transformPosition(path[i]).x,
                         textFromLocal.transformPosition(path[i + 1]).x);
    }
  }
  return parts;
}

/// Moves \p parts so that the first one starts at zero.
LineParts FromFirstPart(LineParts parts) {
  const double start = parts.empty() ? 0 : parts.front().first;
  for (auto& [partStart, partEnd] : parts) {
    partStart -= start;
    partEnd -= start;
  }
  return parts;
}

auto PartsAre(const LineParts& expected) {
  std::vector<testing::Matcher<std::pair<double, double>>> matchers;
  for (const auto& [start, end] : expected) {
    matchers.push_back(
        testing::Pair(testing::DoubleNear(start, 1e-4), testing::DoubleNear(end, 1e-4)));
  }
  return testing::ElementsAreArray(matchers);
}

constexpr std::array<TextDecoration, 3> kAllLines = {
    TextDecoration::Underline, TextDecoration::Overline, TextDecoration::LineThrough};

/// A line has a gap where `dx` moves a character away from the one before it. Each character is 10
/// units wide. The gap is only as long as the `dx`, so the spacing before it stays covered.
TEST(TextDecorationStyle, LineHasAGapWhereDxMovesACharacter) {
  struct Case {
    std::string_view label;
    std::string_view attributes;
    std::string_view content;
    LineParts parts;
  };
  const std::vector<Case> cases = {
      {"no_dx", "", "XXXX", {{0, 40}}},
      {"dx", "dx='0 0 7'", "XXXX", {{0, 20}, {27, 47}}},
      {"dx_wider_than_a_chunk_gap", "dx='0 0 25'", "XXXX", {{0, 20}, {45, 65}}},
      {"every_character", "dx='0 3 3 3'", "XXXX", {{0, 10}, {13, 23}, {26, 36}, {39, 49}}},
      {"first_character", "dx='7'", "XXXX", {{7, 47}}},
      {"tspan", "", "XX<tspan dx='7'>XX</tspan>", {{0, 20}, {27, 47}}},
      {"inside_a_tspan", "", "X<tspan dx='0 7'>XXX</tspan>", {{0, 10}, {10, 20}, {27, 47}}},
      {"letter_spacing", "letter-spacing='5' dx='0 0 7'", "XXXX", {{0, 30}, {37, 62}}},
      {"word_spacing", "word-spacing='6' dx='0 0 7'", "X XX", {{0, 26}, {33, 53}}},
      {"character_that_is_not_shown",
       "dx='0 0 7'",
       "XX<tspan display='none'>X</tspan>XX",
       {{0, 20}, {27, 47}}},
      {"negative_dx", "dx='0 0 -4'", "XXXX", {{0, 36}}},
      {"negative_dx_and_dx", "dx='0 0 -4 9'", "XXXX", {{0, 26}, {35, 45}}},
      {"dx_inside_an_overlap", "dx='0 0 -15 3'", "XXXX", {{0, 28}}},
      {"dx_and_dy", "dx='0 0 7' dy='0 0 5'", "XXXX", {{0, 20}, {27, 47}}},
      {"dy", "dy='0 0 5'", "XXXX", {{0, 20}, {20, 40}}},
  };
  for (const Case& c : cases) {
    const auto text = [&](std::string_view before, std::string_view after) {
      return "<text font-size='20' " + std::string(c.attributes) + ">" + std::string(before) +
             std::string(c.content) + std::string(after) + "</text>";
    };
    for (const TextDecoration line : kAllLines) {
      SCOPED_TRACE(testing::Message() << c.label << ", line " << static_cast<int>(line));
      EXPECT_THAT(PartsAlongText(LinePoints(text("", ""), line, TextDecorationStyle::Solid)),
                  PartsAre(c.parts))
          << "without a path";
      for (const double degrees : {0.0, 30.0, 135.0}) {
        EXPECT_THAT(PartsAlongText(LinePoints(SlopedPath(degrees) +
                                                  text("<textPath href='#line'>", "</textPath>"),
                                              line, TextDecorationStyle::Solid),
                                   degrees),
                    PartsAre(c.parts))
            << "on a straight path at " << degrees << " degrees";
      }
    }
  }
}

/// A font with one glyph for "fi" and a combining acute accent that takes no room.
class LigatureBackend final : public tests::DecorationBackend {
public:
  using tests::DecorationBackend::shapeRun;
  ShapedRun shapeRun(FontHandle font, float size, std::string_view text, size_t begin,
                     size_t length, bool vertical, FontVariant variant,
                     bool forceLogicalOrder) const override {
    ShapedRun run = tests::DecorationBackend::shapeRun(font, size, text, begin, length, vertical,
                                                       variant, forceLogicalOrder);
    std::erase_if(run.glyphs, [&](const auto& glyph) {
      return glyph.cluster > begin && text.substr(glyph.cluster - 1, 2) == "fi";
    });
    for (auto& glyph : run.glyphs) {
      if (text.substr(glyph.cluster, 2) == "\xCC\x81") {
        glyph.xAdvance = 0;
      }
    }
    return run;
  }
};

/// A `dx` at a character that has no place of its own counts at the next character that has one.
TEST(TextDecorationStyle, DxInsideALigatureOrAtAMarkMovesTheNextCharacter) {
  for (const std::string_view content : {"XfiXX", "XX&#x301;XX"}) {
    for (const bool onPath : {false, true}) {
      SCOPED_TRACE(testing::Message() << content << (onPath ? " on a path" : ""));
      const std::string inner =
          onPath ? "<textPath href='#line'>" + std::string(content) + "</textPath>"
                 : std::string(content);
      SVGDocument document = DecorationDocument(SlopedPath(0) + "<text font-size='20' dx='0 0 7'>" +
                                                inner + "</text>");
      auto& registry = document.registry();
      auto& fonts = registry.ctx().get<FontManager>();
      registry.ctx().erase<TextEngine>();
      registry.ctx().emplace<TextEngine>(fonts, registry, std::make_unique<LigatureBackend>());
      EXPECT_THAT(PartsAlongText(
                      LinePoints(document, TextDecoration::Underline, TextDecorationStyle::Solid)),
                  PartsAre({{0, 20}, {27, 47}}));
    }
  }
}

/// `x` starts a text chunk, which a line joins over a gap of up to half the font size. A `dx` at
/// the same character does not change that.
TEST(TextDecorationStyle, DxAtATextChunkKeepsTheRuleForChunks) {
  const auto parts = [](std::string_view attributes) {
    return PartsAlongText(
        LinePoints("<text font-size='20' " + std::string(attributes) + ">XXXX</text>",
                   TextDecoration::Underline, TextDecorationStyle::Solid));
  };
  EXPECT_THAT(parts("x='0 10 29'"), PartsAre({{0, 49}}));
  EXPECT_THAT(parts("x='0 10 25' dx='0 0 4'"), PartsAre({{0, 49}}));
  EXPECT_THAT(parts("x='0 10 31'"), PartsAre({{0, 20}, {31, 51}}));
}

/// `dx` moves all later characters of the text too. In right-to-left text these are to the left. So
/// a positive `dx` moves them over the characters before them, and a negative one opens the gap. On
/// a path, `dx` is a distance along the path before the character.
TEST(TextDecorationStyle, LineOfRightToLeftTextHasAGapWhereDxOpensOne) {
  struct Case {
    std::string_view dx;
    LineParts flat;
    LineParts onPath;
  };
  const std::vector<Case> cases = {
      {"0 0 7", {{0, 33}}, {{0, 10}, {17, 47}}},
      {"0 0 -7", {{0, 20}, {27, 47}}, {{0, 33}}},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.dx);
    const auto text = [&](std::string_view before, std::string_view after) {
      return "<text font-size='20' dx='" + std::string(c.dx) + "'>" + std::string(before) +
             "&#x5d0;&#x5d1;&#x5d2;&#x5d3;" + std::string(after) + "</text>";
    };
    EXPECT_THAT(FromFirstPart(PartsAlongText(LinePoints(text("", ""), TextDecoration::Underline,
                                                        TextDecorationStyle::Solid))),
                PartsAre(c.flat));
    for (const double degrees : {0.0, 30.0}) {
      EXPECT_THAT(
          FromFirstPart(PartsAlongText(
              LinePoints(SlopedPath(degrees) + text("<textPath href='#line'>", "</textPath>"),
                         TextDecoration::Underline, TextDecorationStyle::Solid),
              degrees)),
          PartsAre(c.onPath))
          << "on a straight path at " << degrees << " degrees";
    }
  }
}

/// In vertical text, `dx` moves characters across the line. So the line goes on beside the first
/// part. `dy` moves them along the line, which goes on over the distance.
TEST(TextDecorationStyle, LineOfVerticalTextWithDxAndDy) {
  const auto bounds = [](std::string_view attributes) {
    std::vector<Box2d> result;
    for (const std::vector<Vector2d>& path :
         LinePoints("<text font-size='20' writing-mode='vertical-rl' " + std::string(attributes) +
                        ">XXXX</text>",
                    TextDecoration::LineThrough, TextDecorationStyle::Solid)) {
      Box2d box = Box2d::CreateEmpty(path.at(0));
      for (const Vector2d& point : path) {
        box.addPoint(point);
      }
      result.push_back(box);
    }
    return result;
  };
  const auto across = bounds("dx='0 0 7'");
  ASSERT_THAT(across, testing::SizeIs(2));
  EXPECT_THAT(across[0].topLeft.y, testing::DoubleNear(0, 1e-4));
  EXPECT_THAT(across[0].bottomRight.y, testing::DoubleNear(20, 1e-4));
  EXPECT_THAT(across[1].topLeft.y, testing::DoubleNear(20, 1e-4));
  EXPECT_THAT(across[1].bottomRight.y, testing::DoubleNear(40, 1e-4));
  EXPECT_THAT(across[1].topLeft.x - across[0].topLeft.x, testing::DoubleNear(7, 1e-4));

  const auto along = bounds("dy='0 0 7'");
  ASSERT_THAT(along, testing::SizeIs(1));
  EXPECT_THAT(along[0].topLeft.y, testing::DoubleNear(0, 1e-4));
  EXPECT_THAT(along[0].bottomRight.y, testing::DoubleNear(47, 1e-4));
}

/// Dashes, dots and waves start again after the gap, as they do at the start of a line.
TEST(TextDecorationStyle, PatternOfALineStartsAgainAfterDx) {
  const auto points = [](std::string_view attributes, std::string_view content,
                         TextDecorationStyle style) {
    std::vector<Vector2d> result;
    for (const std::vector<Vector2d>& path :
         LinePoints("<text font-size='20' " + std::string(attributes) + ">" + std::string(content) +
                        "</text>",
                    TextDecoration::Underline, style)) {
      result.insert(result.end(), path.begin(), path.end());
    }
    return result;
  };
  for (const TextDecorationStyle style : {TextDecorationStyle::Double, TextDecorationStyle::Dashed,
                                          TextDecorationStyle::Dotted, TextDecorationStyle::Wavy}) {
    SCOPED_TRACE(static_cast<int>(style));
    std::vector<Vector2d> expected = points("", "XX", style);
    for (const Vector2d& point : points("x='27'", "XX", style)) {
      expected.push_back(point);
    }
    const std::vector<Vector2d> actual = points("dx='0 0 7'", "XXXX", style);
    ASSERT_THAT(actual, testing::SizeIs(expected.size()));
    for (std::size_t i = 0; i < expected.size(); ++i) {
      EXPECT_THAT((actual[i] - expected[i]).length(), testing::Lt(1e-4)) << "point " << i;
    }
  }
}

/// A curve has a gap at `dx` too. A negative `dx` shortens the part before it, so that the two
/// parts do not overlap.
TEST(TextDecorationStyle, LineOnACurveWithDx) {
  struct Case {
    std::string_view attributes;
    std::vector<double> lengths;
  };
  const std::vector<Case> cases = {
      {"dx='0 0 7'", {10, 10, 10, 10}},
      {"dx='0 0 7' letter-spacing='4'", {14, 14, 14, 10}},
      {"dx='0 0 -4'", {10, 6, 10, 10}},
      {"dx='0 0 -15'", {10, 10, 10, 10}},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.attributes);
    std::vector<double> lengths;
    for (const auto& part : EmitWithoutGlyphs(TextOnAnArc(c.attributes, "XXXX"), {}).parts) {
      ASSERT_THAT(part, testing::SizeIs(4));
      lengths.push_back((part[1] - part[0]).length());
    }
    EXPECT_THAT(lengths, testing::Pointwise(testing::DoubleNear(1e-4), c.lengths));
  }
}

/// A character without a glyph keeps its part of the line between two glyphs when `dx` moves it.
TEST(TextDecorationStyle, LineWithDxBeforeACharacterWithoutAGlyph) {
  const std::string text = "<text font-size='20' dx='0 0 7'>XXXX</text>";
  EXPECT_THAT(PartsAlongText(EmitWithoutGlyphs(text, {2}).parts), PartsAre({{0, 20}, {27, 47}}));
  EXPECT_THAT(PartsAlongText(EmitWithoutGlyphs(text, {2, 3}).parts), PartsAre({{0, 20}}));
}

/// Each part is charged to the work allowance before any is built.
TEST(TextDecorationStyle, LinePartsBetweenGapsCountForTheAllowance) {
  const std::string text = "<text font-size='20' dx='0 3 3 3'>XXXX</text>";
  constexpr std::size_t kAllowance = Path::kMaximumGeometryQueryWork;
  const auto all = EmitWithoutGlyphs(text, {});
  ASSERT_THAT(PartsAlongText(all.parts), testing::SizeIs(4));
  const std::size_t work = kAllowance - all.remaining;
  const auto whole = EmitWithoutGlyphs("<text font-size='20'>XXXX</text>", {});
  // The glyphs cost the same in both texts. Each of the three further parts adds the four points of
  // its bar.
  EXPECT_THAT(work, testing::Eq(kAllowance - whole.remaining + 3 * 4));

  const auto exact = EmitWithoutGlyphs(text, {}, TextDecoration::Underline, work);
  EXPECT_THAT(PartsAlongText(exact.parts), testing::SizeIs(4));
  EXPECT_THAT(exact.refused, testing::IsFalse());

  const auto tooMuch = EmitWithoutGlyphs(text, {}, TextDecoration::Underline, work - 1);
  EXPECT_THAT(tooMuch.parts, testing::IsEmpty());
  EXPECT_THAT(tooMuch.refused, testing::IsTrue());
  EXPECT_THAT(tooMuch.remaining, testing::Eq(0u));
}

/// The pictures of a text with `dx`, without a path and on a straight one. With a negative `dx`, a
/// translucent line has one tone.
TEST(TextDecorationStyle, PictureOfALineWithDx) {
  struct Case {
    std::string_view label;
    std::string_view dx;
    std::array<int, 4> glyphs;
    std::string_view lineParts;
  };
  constexpr Case kCases[] = {
      {"dx_gap", "0 0 7", {10, 20, 37, 47}, "M10 41H30V43H10ZM37 41H57V43H37Z"},
      {"dx_overlap", "0 0 -4", {10, 20, 26, 36}, "M10 41H46V43H10Z"},
  };
  for (const Case& c : kCases) {
    std::string expected =
        "<path fill='red' fill-opacity='0.5' d='" + std::string(c.lineParts) + "'/>";
    for (const int x : c.glyphs) {
      expected += "<rect fill='red' fill-opacity='0.5' x='" + std::to_string(x) +
                  "' y='38' width='1' height='2'/>";
    }
    const std::string attributes =
        "font-size='20' fill='red' fill-opacity='0.5' dx='" + std::string(c.dx) +
        "' style='text-decoration:underline;text-decoration-thickness:2px'";
    editor::tests::CompareBitmapToBitmap(
        RenderDecorationScene("<text x='10' y='40' " + attributes + ">XXXX</text>"),
        RenderDecorationScene(expected), std::string(c.label),
        editor::tests::PixelmatchIdentityParams());
    editor::tests::CompareBitmapToBitmap(
        RenderDecorationScene("<path id='p' fill='none' d='M10 40H90'/><text " + attributes +
                              "><textPath href='#p'>XXXX</textPath></text>"),
        RenderDecorationScene(expected), std::string(c.label) + "_on_a_path",
        editor::tests::PixelmatchIdentityParams());
  }
}

/// The underline of a text on a sloped path looks like one bar, turned with the path, that is as
/// long as the text.
TEST(TextDecorationStyle, UnderlineOnASlopedPathHasNoGaps) {
  for (const double degrees : {20.0, 45.0, 90.0, 135.0, 180.0, -60.0}) {
    SCOPED_TRACE(degrees);
    const auto scene = [&](std::string_view bar, std::string_view style) {
      return RenderDecorationScene(
          "<g transform='translate(50.3 50.2)'>" + SlopedPath(degrees) + std::string(bar) +
          "<text font-size='20' fill='red' letter-spacing='2' style='" + std::string(style) +
          "'><textPath href='#line'>XXXX</textPath></text></g>");
    };
    // The text is 46 units long: four advances of 10 units with 2 units between them.
    const Transform2d turn = Transform2d::Rotate(degrees * MathConstants<double>::kDegToRad);
    std::ostringstream bar;
    bar << std::setprecision(17) << "<path fill='red' d='";
    char command = 'M';
    for (const Vector2d& corner :
         {Vector2d(0, 0), Vector2d(46, 0), Vector2d(46, 4), Vector2d(0, 4)}) {
      const Vector2d point = turn.transformPosition(corner);
      bar << command << point.x << " " << point.y;
      command = 'L';
    }
    bar << "Z'/>";
    editor::tests::CompareBitmapToBitmap(
        scene("", "text-decoration:underline;text-decoration-thickness:4px"), scene(bar.str(), ""),
        "underline_at_" + std::to_string(static_cast<int>(degrees)) + "_degrees",
        editor::tests::PixelmatchIdentityParams());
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

TEST(TextUnderlineOffsetAndPosition, OffsetShiftsUnderlineOutwardAndInward) {
  // SPEC: CSS Text Decoration 4 section 2.8.1 measures explicit offsets from the alphabetic
  // baseline (y=40) with line thickness extending outward when text-underline-position is auto.
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='40' font-size='20' fill='red' "
                            "style='text-decoration:underline;text-decoration-thickness:2px;"
                            "text-underline-offset:0px'>XX</text>"),
      RenderDecorationScene("<rect x='10' y='40' width='20' height='2' fill='red'/>" +
                            std::string(kRedGlyphs)),
      "underline_offset_zero", editor::tests::PixelmatchIdentityParams());
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='40' font-size='20' fill='red' "
                            "style='text-decoration:underline;text-decoration-thickness:2px;"
                            "text-underline-offset:3px'>XX</text>"),
      RenderDecorationScene("<rect x='10' y='43' width='20' height='2' fill='red'/>" +
                            std::string(kRedGlyphs)),
      "underline_offset_positive", editor::tests::PixelmatchIdentityParams());
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='40' font-size='20' fill='red' "
                            "style='text-decoration:underline;text-decoration-thickness:2px;"
                            "text-underline-offset:-1px'>XX</text>"),
      RenderDecorationScene("<rect x='10' y='39' width='20' height='2' fill='red'/>" +
                            std::string(kRedGlyphs)),
      "underline_offset_negative", editor::tests::PixelmatchIdentityParams());
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='40' font-size='20' fill='red' "
                            "style='text-decoration:underline;text-decoration-thickness:2px;"
                            "text-underline-offset:10%'>XX</text>"),
      RenderDecorationScene("<rect x='10' y='42' width='20' height='2' fill='red'/>" +
                            std::string(kRedGlyphs)),
      "underline_offset_percent", editor::tests::PixelmatchIdentityParams());
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='40' font-size='20' fill='red' "
                            "style='text-decoration:underline;text-decoration-thickness:2px;"
                            "text-underline-position:from-font;"
                            "text-underline-offset:3px'>XX</text>"),
      RenderDecorationScene("<rect x='10' y='44' width='20' height='2' fill='red'/>" +
                            std::string(kRedGlyphs)),
      "underline_offset_from_font", editor::tests::PixelmatchIdentityParams());
}

TEST(TextUnderlineOffsetAndPosition, InheritedLineHeightUnitUsesDeclaringMetrics) {
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<g style='line-height:10px;text-underline-offset:1lh'>"
                            "<text x='10' y='40' font-size='20' fill='red' "
                            "style='line-height:50px;text-decoration:underline;"
                            "text-decoration-thickness:2px'>XX</text></g>"),
      RenderDecorationScene("<rect x='10' y='50' width='20' height='2' fill='red'/>" +
                            std::string(kRedGlyphs)),
      "underline_offset_inherited_lh", editor::tests::PixelmatchIdentityParams());
}

TEST(TextUnderlineOffsetAndPosition, SupportsViewportAndChUnits) {
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='40' font-size='20' fill='red' "
                            "style='text-decoration:underline;text-decoration-thickness:2px;"
                            "text-underline-offset:10vw'>XX</text>"),
      RenderDecorationScene("<rect x='10' y='50' width='20' height='2' fill='red'/>" +
                            std::string(kRedGlyphs)),
      "underline_offset_vw_unit", editor::tests::PixelmatchIdentityParams());
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='40' font-size='20' fill='red' "
                            "style='text-decoration:underline;text-decoration-thickness:2px;"
                            "text-underline-offset:1ch'>XX</text>"),
      RenderDecorationScene("<text x='10' y='40' font-size='20' fill='red' "
                            "style='text-decoration:underline;text-decoration-thickness:2px;"
                            "text-underline-offset:calc(1ch)'>XX</text>"),
      "underline_offset_ch_matches_calc", editor::tests::PixelmatchIdentityParams());
}

TEST(TextUnderlineOffsetAndPosition, UnderPlacesBandBelowDescenders) {
  // DecorationBackend at font-size 20 has descent -4px, so `under` places the top edge at y=44.
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='40' font-size='20' fill='red' "
                            "style='text-decoration:underline;text-decoration-thickness:2px;"
                            "text-underline-position:under'>XX</text>"),
      RenderDecorationScene("<rect x='10' y='44' width='20' height='2' fill='red'/>" +
                            std::string(kRedGlyphs)),
      "underline_position_under", editor::tests::PixelmatchIdentityParams());
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='40' font-size='20' fill='red' "
                            "style='text-decoration:underline;text-decoration-thickness:2px;"
                            "text-underline-position:under;text-underline-offset:2px'>XX</text>"),
      RenderDecorationScene("<rect x='10' y='46' width='20' height='2' fill='red'/>" +
                            std::string(kRedGlyphs)),
      "underline_position_under_with_offset", editor::tests::PixelmatchIdentityParams());
}

TEST(TextUnderlineOffsetAndPosition, VerticalLeftAndRightSelectOppositeSides) {
  // Sideways-rl turns horizontal +y toward -x (left) and -y toward +x (right).
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(
          "<text x='50' y='20' font-size='20' fill='red' "
          "style='writing-mode:sideways-rl;text-decoration:underline;"
          "text-decoration-thickness:2px;text-underline-position:left'>XX</text>"),
      RenderDecorationScene("<g transform='matrix(0 1 -1 0 50 20)'>"
                            "<rect x='0' y='4' width='20' height='2' fill='red'/>"
                            "<rect x='0' y='-2' width='1' height='2' fill='red'/>"
                            "<rect x='10' y='-2' width='1' height='2' fill='red'/></g>"),
      "underline_position_vertical_left", editor::tests::PixelmatchIdentityParams());
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(
          "<text x='50' y='20' font-size='20' fill='red' "
          "style='writing-mode:sideways-rl;text-decoration:underline;"
          "text-decoration-thickness:2px;text-underline-position:right'>XX</text>"),
      RenderDecorationScene("<g transform='matrix(0 1 -1 0 50 20)'>"
                            "<rect x='0' y='-18' width='20' height='2' fill='red'/>"
                            "<rect x='0' y='-2' width='1' height='2' fill='red'/>"
                            "<rect x='10' y='-2' width='1' height='2' fill='red'/></g>"),
      "underline_position_vertical_right", editor::tests::PixelmatchIdentityParams());
}

TEST(TextShadow, SharpShadowPaintsBehindTextInReverseOrder) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='40' font-size='20' fill='red' "
                            "style='text-shadow:5px 6px 0 blue, 5px 6px 0 lime'>XX</text>"),
      RenderDecorationScene("<rect x='15' y='44' width='1' height='2' fill='lime'/>"
                            "<rect x='25' y='44' width='1' height='2' fill='lime'/>"
                            "<rect x='15' y='44' width='1' height='2' fill='blue'/>"
                            "<rect x='25' y='44' width='1' height='2' fill='blue'/>" +
                            std::string(kRedGlyphs)),
      "text_shadow_sharp_reverse_order", editor::tests::PixelmatchIdentityParams());
}

TEST(TextShadow, PerSpanShadowAppliesOnlyToDeclaringSpan) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='40' font-size='20' fill='red'>X"
                            "<tspan style='text-shadow:4px 5px 0 blue'>X</tspan></text>"),
      RenderDecorationScene("<rect x='24' y='43' width='1' height='2' fill='blue'/>" +
                            std::string(kRedGlyphs)),
      "text_shadow_per_span", editor::tests::PixelmatchIdentityParams());
}

TEST(TextShadow, BlurredShadowMatchesFilterDropShadow) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='40' font-size='20' fill='red' "
                            "style='text-shadow:6px 4px 4px blue'>XX</text>"),
      RenderDecorationScene(
          "<defs><filter id='s' x='-50%' y='-50%' width='200%' height='200%' "
          "color-interpolation-filters='sRGB'>"
          "<feGaussianBlur in='SourceAlpha' stdDeviation='2'/>"
          "<feOffset dx='6' dy='4' result='a'/>"
          "<feFlood flood-color='blue'/>"
          "<feComposite operator='in' in2='a'/>"
          "<feMerge><feMergeNode/><feMergeNode in='SourceGraphic'/></feMerge>"
          "</filter></defs>"
          "<text x='10' y='40' font-size='20' fill='red' filter='url(#s)'>XX</text>"),
      "text_shadow_blurred_matches_filter", editor::tests::PixelmatchIdentityParams());
}

TEST(TextEmphasis, GeometrySkipsSpacesAndPunctuationAndResolvesAutoShape) {
  auto doc = DecorationDocument("<text font-size='20'>X</text>");
  auto& engine = doc.registry().ctx().get<TextEngine>();
  TextRun run;
  run.font = doc.registry().ctx().get<FontManager>().defaultFont();
  run.writingMode = WritingMode::HorizontalTb;
  run.glyphs = {
      {.glyphIndex = 3, .xPosition = 0, .yPosition = 40, .xAdvance = 10, .cluster = 0},
      {.glyphIndex = 3, .xPosition = 10, .yPosition = 40, .xAdvance = 10, .cluster = 1},
      {.glyphIndex = 3, .xPosition = 20, .yPosition = 40, .xAdvance = 10, .cluster = 2},
      {.glyphIndex = 3, .xPosition = 30, .yPosition = 40, .xAdvance = 10, .cluster = 3},
  };
  std::vector<Path> marks;
  std::size_t work = Path::kMaximumGeometryQueryWork;
  components::ResolvedTextEmphasis emp;
  emp.style = {TextEmphasisStyle::Kind::FilledAutoShape, {}};
  emp.color = css::RGBA::RGB(255, 0, 0);
  EmitTextEmphasisPaths(run, emp, "A ,B", 20.0f, engine, work,
                        [&](const Path& p) { marks.push_back(p); });
  ASSERT_THAT(marks, testing::SizeIs(2));
  EXPECT_LT(marks[0].bounds().bottomRight.y, 24.0);
  EXPECT_LT(marks[1].bounds().bottomRight.y, 24.0);
  EXPECT_LT((marks[0].bounds().topLeft.x + marks[0].bounds().bottomRight.x) * 0.5, 10.0);
  EXPECT_GT((marks[1].bounds().topLeft.x + marks[1].bounds().bottomRight.x) * 0.5, 30.0);

  marks.clear();
  emp.style = {TextEmphasisStyle::Kind::OpenCircle, {}};
  emp.position.horizontal = TextEmphasisPosition::Horizontal::Under;
  EmitTextEmphasisPaths(run, emp, "A ,B", 20.0f, engine, work,
                        [&](const Path& p) { marks.push_back(p); });
  ASSERT_THAT(marks, testing::SizeIs(2));
  EXPECT_GT(marks[0].bounds().topLeft.y, 44.0);
  const auto closeCount = [](const Path& path) {
    return std::count_if(
        path.commands().begin(), path.commands().end(),
        [](const Path::Command& cmd) { return cmd.verb == Path::Verb::ClosePath; });
  };
  EXPECT_EQ(closeCount(marks[0]), 2);

  marks.clear();
  run.writingMode = WritingMode::VerticalRl;
  run.glyphs = {
      {.glyphIndex = 3,
       .xPosition = 50,
       .yPosition = 20,
       .xAdvance = 0,
       .yAdvance = 10,
       .cluster = 0},
  };
  emp.style = {TextEmphasisStyle::Kind::FilledAutoShape, {}};
  emp.position.vertical = TextEmphasisPosition::Vertical::Right;
  EmitTextEmphasisPaths(run, emp, "A", 20.0f, engine, work,
                        [&](const Path& p) { marks.push_back(p); });
  ASSERT_THAT(marks, testing::SizeIs(1));
  // Vertical `filled` resolves to sesame (polygon with 4 edges), placed to the right of x=50.
  EXPECT_EQ(closeCount(marks[0]), 1);
  EXPECT_GT((marks[0].bounds().topLeft.x + marks[0].bounds().bottomRight.x) * 0.5, 50.0);
  EXPECT_THAT(marks[0].commands(), testing::SizeIs(5));
}

TEST(TextEmphasis, RetainsMarkOnSpaceWithCombiningCharacter) {
  auto doc = DecorationDocument("<text font-size='20'>X</text>");
  auto& engine = doc.registry().ctx().get<TextEngine>();
  TextRun run;
  run.font = doc.registry().ctx().get<FontManager>().defaultFont();
  run.writingMode = WritingMode::HorizontalTb;
  run.glyphs = {
      {.glyphIndex = 3, .xPosition = 0, .yPosition = 40, .xAdvance = 10, .cluster = 0},
      {.glyphIndex = 3, .xPosition = 10, .yPosition = 40, .xAdvance = 10, .cluster = 1},
  };
  std::vector<Path> marks;
  std::size_t work = Path::kMaximumGeometryQueryWork;
  components::ResolvedTextEmphasis emp;
  emp.style = {TextEmphasisStyle::Kind::FilledDot, {}};
  emp.color = css::RGBA::RGB(255, 0, 0);
  EmitTextEmphasisPaths(run, emp, " \x20\xCC\x81", 20.0f, engine, work,
                        [&](const Path& p) { marks.push_back(p); });
  ASSERT_THAT(marks, testing::SizeIs(1));
  EXPECT_THAT((marks[0].bounds().topLeft.x + marks[0].bounds().bottomRight.x) * 0.5,
              testing::DoubleNear(15.0, 0.25));
}

TEST(TextEmphasis, CustomMarkPreservesFontVariantAndSmallCapsSynthesis) {
  class VariantRecordingBackend final : public tests::DecorationBackend {
  public:
    explicit VariantRecordingBackend(std::vector<FontVariant>& seen) : seen_(seen) {}
    using tests::DecorationBackend::shapeRun;
    ShapedRun shapeRun(FontHandle font, float size, std::string_view text, size_t begin,
                       size_t length, bool vertical, FontVariant variant,
                       bool forceLogicalOrder) const override {
      seen_.push_back(variant);
      return tests::DecorationBackend::shapeRun(font, size, text, begin, length, vertical, variant,
                                                forceLogicalOrder);
    }

  private:
    std::vector<FontVariant>& seen_;
  };
  std::vector<FontVariant> seen;
  SVGDocument doc = DecorationDocument("<text font-size='20'>X</text>");
  auto& registry = doc.registry();
  auto& fonts = registry.ctx().get<FontManager>();
  registry.ctx().erase<TextEngine>();
  registry.ctx().emplace<TextEngine>(fonts, registry,
                                     std::make_unique<VariantRecordingBackend>(seen));
  auto& engine = registry.ctx().get<TextEngine>();
  TextRun run;
  run.font = fonts.defaultFont();
  run.glyphs = {{.glyphIndex = 3, .xPosition = 0, .yPosition = 40, .xAdvance = 10, .cluster = 0}};
  components::ResolvedTextEmphasis emp;
  emp.style = {TextEmphasisStyle::Kind::String, RcString("a")};
  emp.color = css::RGBA::RGB(255, 0, 0);
  components::ComputedTextComponent::TextSpan span;
  span.fontVariant = FontVariant::SmallCaps;
  span.fontSynthesisSmallCaps = FontSynthesisSmallCaps::Auto;
  std::size_t work = Path::kMaximumGeometryQueryWork;
  std::vector<Path> marks;
  EmitTextEmphasisPaths(
      run, emp, "X", 20.0f, engine, work, [&](const Path& p) { marks.push_back(p); }, &span);
  span.fontSynthesisSmallCaps = FontSynthesisSmallCaps::None;
  EmitTextEmphasisPaths(
      run, emp, "X", 20.0f, engine, work, [&](const Path& p) { marks.push_back(p); }, &span);
  EXPECT_THAT(seen, testing::ElementsAre(FontVariant::SmallCaps, FontVariant::Normal));
}

TEST(TextEmphasis, RendersFilledOpenAndCurrentColorMarksExactly) {
  constexpr std::string_view kOneRedGlyph = "<rect x='10' y='38' width='1' height='2' fill='red'/>";
  // DecorationBackend at font-size 20: ascent 16, descent -4, markSize 10.
  // Glyph center x = 15, over center y = 40 - 16 - 6 = 18, under center y = 40 + 4 + 6 = 50.
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='40' font-size='20' fill='red' color='lime' "
                            "style='text-emphasis:filled triangle'>X</text>"),
      RenderDecorationScene("<polygon points='15,14.4 18.6,20.8 11.4,20.8' fill='lime'/>" +
                            std::string(kOneRedGlyph)),
      "emphasis_filled_triangle_currentcolor", editor::tests::PixelmatchIdentityParams());
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='40' font-size='20' fill='none' "
                            "style='text-emphasis:filled triangle blue'>X</text>"),
      RenderDecorationScene("<polygon points='15,14.4 18.6,20.8 11.4,20.8' fill='blue'/>"),
      "emphasis_filled_triangle_fill_none", editor::tests::PixelmatchIdentityParams());
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(
          "<text x='10' y='40' font-size='20' fill='red' "
          "style='text-emphasis:open triangle blue;text-emphasis-position:under'>X</text>"),
      RenderDecorationScene("<path fill='blue' d='M15,46.4 L18.6,52.8 L11.4,52.8 Z "
                            "M13,51.9 L17,51.9 L15,48.2 Z'/>" +
                            std::string(kOneRedGlyph)),
      "emphasis_open_triangle_under", editor::tests::PixelmatchIdentityParams());
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='40' font-size='20' fill='red' "
                            "style='text-emphasis:filled dot blue'>X</text>"),
      RenderDecorationScene("<circle cx='15' cy='18' r='2.2' fill='blue'/>" +
                            std::string(kOneRedGlyph)),
      "emphasis_filled_dot", editor::tests::PixelmatchIdentityParams());
}

TEST(TextShadow, PreservesPatternPaintAcrossShadowAndForeground) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(
          "<defs><pattern id='p' width='10' height='10' patternUnits='userSpaceOnUse'>"
          "<rect width='10' height='10' fill='red'/></pattern></defs>"
          "<text x='10' y='40' font-size='20' fill='url(#p)' "
          "style='text-shadow:5px 6px 0 blue'>XX</text>"),
      RenderDecorationScene("<rect x='15' y='44' width='1' height='2' fill='blue'/>"
                            "<rect x='25' y='44' width='1' height='2' fill='blue'/>" +
                            std::string(kRedGlyphs)),
      "text_shadow_pattern_preserved", editor::tests::PixelmatchIdentityParams());
}

TEST(TextShadow, IncludesLargeSpanAndUnderlineOffsetWithoutClipping) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='40' font-size='10' fill='red'>"
                            "<tspan font-size='20' style='text-decoration:underline;"
                            "text-decoration-thickness:2px;text-underline-offset:12px;"
                            "text-shadow:4px 5px 0 blue'>XX</tspan></text>"),
      RenderDecorationScene("<rect x='14' y='57' width='20' height='2' fill='blue'/>"
                            "<rect x='14' y='43' width='1' height='2' fill='blue'/>"
                            "<rect x='24' y='43' width='1' height='2' fill='blue'/>"
                            "<rect x='10' y='52' width='20' height='2' fill='red'/>" +
                            std::string(kRedGlyphs)),
      "text_shadow_large_span_and_underline_offset", editor::tests::PixelmatchIdentityParams());
}

TEST(TextEmphasis, KeepsSymbolsAndAuthorPunctuationMarkString) {
  auto doc = DecorationDocument("<text font-size='20'>X</text>");
  auto& engine = doc.registry().ctx().get<TextEngine>();
  TextRun run;
  run.font = doc.registry().ctx().get<FontManager>().defaultFont();
  run.writingMode = WritingMode::HorizontalTb;
  run.glyphs = {
      {.glyphIndex = 3, .xPosition = 0, .yPosition = 40, .xAdvance = 10, .cluster = 0},
      {.glyphIndex = 3, .xPosition = 10, .yPosition = 40, .xAdvance = 10, .cluster = 1},
      {.glyphIndex = 3, .xPosition = 20, .yPosition = 40, .xAdvance = 10, .cluster = 2},
      {.glyphIndex = 3, .xPosition = 30, .yPosition = 40, .xAdvance = 10, .cluster = 3},
      {.glyphIndex = 3, .xPosition = 40, .yPosition = 40, .xAdvance = 10, .cluster = 4},
  };
  std::vector<Path> marks;
  std::size_t work = Path::kMaximumGeometryQueryWork;
  components::ResolvedTextEmphasis emp;
  emp.style = {TextEmphasisStyle::Kind::String, RcString("!")};
  emp.color = css::RGBA::RGB(0, 0, 255);
  EmitTextEmphasisPaths(run, emp, "A$+!B", 20.0f, engine, work,
                        [&](const Path& p) { marks.push_back(p); });
  // Content skips `!` (punctuation) while keeping `$` and `+` (symbols); author mark `!` renders.
  EXPECT_THAT(marks, testing::SizeIs(4));
}

TEST(TextEmphasis, CustomMarkPreservesCompleteFirstGrapheme) {
  class CombiningMarkBackend final : public tests::DecorationBackend {
  public:
    mutable std::string lastShapedUtf8;

    Path glyphOutline(FontHandle, int glyphIndex, float) const override {
      if (glyphIndex == 10) {
        return PathBuilder().addRect(Box2d::FromXYWH(0, -6, 6, 6)).build();
      }
      if (glyphIndex == 11) {
        return PathBuilder().addRect(Box2d::FromXYWH(0, -3, 4, 3)).build();
      }
      if (glyphIndex == 12) {
        return PathBuilder().addRect(Box2d::FromXYWH(0, -100, 100, 100)).build();
      }
      return Path();
    }

    ShapedRun shapeRun(FontHandle, float, std::string_view text, size_t begin, size_t length, bool,
                       FontVariant, bool) const override {
      const std::string_view slice = text.substr(begin, std::min(length, text.size() - begin));
      lastShapedUtf8.assign(slice.data(), slice.size());
      ShapedRun run;
      for (size_t offset = 0; offset < slice.size();) {
        const auto [cp, bytes] = Utf8::NextCodepoint(slice.substr(offset));
        if (bytes <= 0) {
          break;
        }
        if (cp == U'e') {
          run.glyphs.push_back(
              {.glyphIndex = 10, .xAdvance = 8, .cluster = static_cast<uint32_t>(offset)});
        } else if (cp == 0x0301) {
          run.glyphs.push_back({.glyphIndex = 11,
                                .xAdvance = 0,
                                .xKern = 1,
                                .xOffset = -5,
                                .yOffset = -9,
                                .cluster = static_cast<uint32_t>(offset)});
        } else {
          run.glyphs.push_back(
              {.glyphIndex = 12, .xAdvance = 12, .cluster = static_cast<uint32_t>(offset)});
        }
        offset += static_cast<size_t>(bytes);
      }
      return run;
    }
  };

  SVGDocument doc = DecorationDocument("<text font-size='20'>X</text>");
  auto& registry = doc.registry();
  auto& fonts = registry.ctx().get<FontManager>();
  auto backend = std::make_unique<CombiningMarkBackend>();
  const CombiningMarkBackend* backendPtr = backend.get();
  registry.ctx().erase<TextEngine>();
  registry.ctx().emplace<TextEngine>(fonts, registry, std::move(backend));
  auto& engine = registry.ctx().get<TextEngine>();

  TextRun run;
  run.font = fonts.defaultFont();
  run.writingMode = WritingMode::HorizontalTb;
  run.glyphs = {{.glyphIndex = 10, .xPosition = 0, .yPosition = 40, .xAdvance = 10, .cluster = 0}};
  std::vector<Path> marks;
  std::size_t work = Path::kMaximumGeometryQueryWork;
  components::ResolvedTextEmphasis emp;
  emp.style = {TextEmphasisStyle::Kind::String, RcString("e\xCC\x81x")};
  emp.color = css::RGBA::RGB(0, 0, 255);
  EmitTextEmphasisPaths(run, emp, "A", 20.0f, engine, work,
                        [&](const Path& p) { marks.push_back(p); });

  EXPECT_EQ(backendPtr->lastShapedUtf8, "e\xCC\x81");
  ASSERT_THAT(marks, testing::SizeIs(1));
  const Box2d bounds = marks.front().bounds();
  EXPECT_THAT(bounds.bottomRight.x - bounds.topLeft.x, testing::DoubleNear(8.0, 0.01));
  EXPECT_THAT(bounds.bottomRight.y - bounds.topLeft.y, testing::DoubleNear(12.0, 0.01));
  int moveCount = 0;
  for (const Path::Command& cmd : marks.front().commands()) {
    if (cmd.verb == Path::Verb::MoveTo) {
      ++moveCount;
    }
  }
  EXPECT_EQ(moveCount, 2);
}

TEST(TextEmphasis, CustomMarkBudgetPreventsShapingAndDecodeWhenExhausted) {
  class CountingDecorationBackend final : public tests::DecorationBackend {
  public:
    mutable int shapeCalls = 0;
    mutable int outlineCalls = 0;
    mutable bool manyGlyphs = false;

    Path glyphOutline(FontHandle, int, float) const override {
      ++outlineCalls;
      return PathBuilder().addRect(Box2d::FromXYWH(0, -6, 6, 6)).build();
    }

    ShapedRun shapeRun(FontHandle, float, std::string_view, size_t, size_t, bool, FontVariant,
                       bool) const override {
      ++shapeCalls;
      ShapedRun run;
      const int count = manyGlyphs ? 17 : 2;
      for (int i = 0; i < count; ++i) {
        run.glyphs.push_back(
            {.glyphIndex = 10, .xAdvance = 8, .cluster = static_cast<uint32_t>(i)});
      }
      return run;
    }
  };

  SVGDocument doc = DecorationDocument("<text font-size='20'>X</text>");
  auto& registry = doc.registry();
  auto& fonts = registry.ctx().get<FontManager>();
  auto backend = std::make_unique<CountingDecorationBackend>();
  const CountingDecorationBackend* backendPtr = backend.get();
  registry.ctx().erase<TextEngine>();
  registry.ctx().emplace<TextEngine>(fonts, registry, std::move(backend));
  auto& engine = registry.ctx().get<TextEngine>();

  TextRun run;
  run.font = fonts.defaultFont();
  run.writingMode = WritingMode::HorizontalTb;
  run.glyphs = {{.glyphIndex = 10, .xPosition = 0, .yPosition = 40, .xAdvance = 10, .cluster = 0}};
  components::ResolvedTextEmphasis emp;
  emp.style = {TextEmphasisStyle::Kind::String, RcString("e\xCC\x81")};
  emp.color = css::RGBA::RGB(0, 0, 255);
  std::vector<Path> marks;

  // Already exhausted work skips shaping and outline decoding entirely.
  std::size_t work = 0;
  EmitTextEmphasisPaths(run, emp, "A", 20.0f, engine, work,
                        [&](const Path& p) { marks.push_back(p); });
  EXPECT_EQ(backendPtr->shapeCalls, 0);
  EXPECT_EQ(backendPtr->outlineCalls, 0);
  EXPECT_THAT(marks, testing::IsEmpty());

  // Oversized combining sequence fails closed before shaping.
  std::string longGrapheme = "e";
  for (int i = 0; i < 20; ++i) {
    longGrapheme += "\xCC\x81";
  }
  components::ResolvedTextEmphasis longEmp = emp;
  longEmp.style.text = RcString(longGrapheme);
  work = Path::kMaximumGeometryQueryWork;
  EmitTextEmphasisPaths(run, longEmp, "A", 20.0f, engine, work,
                        [&](const Path& p) { marks.push_back(p); });
  EXPECT_EQ(backendPtr->shapeCalls, 0);
  EXPECT_EQ(backendPtr->outlineCalls, 0);
  EXPECT_THAT(marks, testing::IsEmpty());

  // Work smaller than the shaping input byte count rejects before shaping.
  work = 1;
  EmitTextEmphasisPaths(run, emp, "A", 20.0f, engine, work,
                        [&](const Path& p) { marks.push_back(p); });
  EXPECT_EQ(work, 0u);
  EXPECT_EQ(backendPtr->shapeCalls, 0);
  EXPECT_EQ(backendPtr->outlineCalls, 0);
  EXPECT_THAT(marks, testing::IsEmpty());

  // Shaping expanding past the glyph cap stops before decoding any glyph outline.
  backendPtr->manyGlyphs = true;
  work = Path::kMaximumGeometryQueryWork;
  EmitTextEmphasisPaths(run, emp, "A", 20.0f, engine, work,
                        [&](const Path& p) { marks.push_back(p); });
  EXPECT_EQ(backendPtr->shapeCalls, 1);
  EXPECT_EQ(backendPtr->outlineCalls, 0);
  EXPECT_THAT(marks, testing::IsEmpty());
}

TEST(TextEmphasis, CustomMarkRespectsFontSynthesisPermission) {
  class SynthesisRecordingBackend final : public tests::DecorationBackend {
  public:
    mutable std::vector<bool> obliqueFlags;

    Path glyphOutline(FontHandle, int, float) const override {
      ADD_FAILURE() << "Expected explicit allowSyntheticOblique overload";
      return Path();
    }

    Path glyphOutline(FontHandle, int, float, bool allowSyntheticOblique) const override {
      obliqueFlags.push_back(allowSyntheticOblique);
      return PathBuilder().addRect(Box2d::FromXYWH(0, -6, 6, 6)).build();
    }

    Path glyphOutlineWithVariations(FontHandle, int, float, bool allowSyntheticOblique,
                                    const FontVariationSettings&) const override {
      obliqueFlags.push_back(allowSyntheticOblique);
      return PathBuilder().addRect(Box2d::FromXYWH(0, -6, 6, 6)).build();
    }

    ShapedRun shapeRun(FontHandle, float, std::string_view, size_t, size_t, bool, FontVariant,
                       bool) const override {
      ShapedRun run;
      run.glyphs.push_back({.glyphIndex = 10, .xAdvance = 8, .cluster = 0});
      return run;
    }
  };

  SVGDocument doc = DecorationDocument("<text font-size='20'>X</text>");
  auto& registry = doc.registry();
  auto& fonts = registry.ctx().get<FontManager>();
  auto backend = std::make_unique<SynthesisRecordingBackend>();
  const SynthesisRecordingBackend* backendPtr = backend.get();
  registry.ctx().erase<TextEngine>();
  registry.ctx().emplace<TextEngine>(fonts, registry, std::move(backend));
  auto& engine = registry.ctx().get<TextEngine>();

  TextRun run;
  run.font = fonts.defaultFont();
  run.writingMode = WritingMode::HorizontalTb;
  run.glyphs = {{.glyphIndex = 10, .xPosition = 0, .yPosition = 40, .xAdvance = 10, .cluster = 0}};
  components::ComputedTextComponent::TextSpan span;
  span.fontStyle.style = FontStyle::Italic;
  span.fontSynthesisStyle = FontSynthesisStyle::None;
  components::ResolvedTextEmphasis emp;
  emp.style = {TextEmphasisStyle::Kind::String, RcString("A")};
  emp.color = css::RGBA::RGB(0, 0, 255);
  std::size_t work = Path::kMaximumGeometryQueryWork;
  EmitTextEmphasisPaths(run, emp, "X", 20.0f, engine, work, [](const Path&) {}, &span);
  span.fontSynthesisStyle = FontSynthesisStyle::Auto;
  work = Path::kMaximumGeometryQueryWork;
  EmitTextEmphasisPaths(run, emp, "X", 20.0f, engine, work, [](const Path&) {}, &span);
  EXPECT_THAT(backendPtr->obliqueFlags, testing::ElementsAre(false, true));
}

TEST(TextEmphasis, HorizontalVerticalTextPathAggregatesMultiGlyphCluster) {
  SVGDocument doc = DecorationDocument("<text font-size='20'>X</text>");
  auto& registry = doc.registry();
  auto& fonts = registry.ctx().get<FontManager>();
  auto& engine = registry.ctx().get<TextEngine>();

  TextRun run;
  run.font = fonts.defaultFont();
  run.writingMode = WritingMode::HorizontalTb;
  run.onPath = true;
  run.glyphs = {
      {.glyphIndex = 10,
       .xPosition = 100,
       .yPosition = 10,
       .xAdvance = 10,
       .rotateDegrees = 90,
       .cluster = 0},
      {.glyphIndex = 11,
       .xPosition = 100,
       .yPosition = 20,
       .xAdvance = 6,
       .rotateDegrees = 90,
       .cluster = 0},
  };
  components::ResolvedTextEmphasis emp;
  emp.style = {TextEmphasisStyle::Kind::FilledDot, RcString()};
  emp.color = css::RGBA::RGB(0, 0, 255);
  std::vector<Path> marks;
  std::size_t work = Path::kMaximumGeometryQueryWork;
  EmitTextEmphasisPaths(run, emp, "\xE0\xA4\x95\xE0\xA4\xBF", 20.0f, engine, work,
                        [&](const Path& p) { marks.push_back(p); });
  ASSERT_THAT(marks, testing::SizeIs(1));
  const Box2d bounds = marks[0].bounds();
  EXPECT_THAT((bounds.topLeft.y + bounds.bottomRight.y) * 0.5, testing::DoubleNear(18.0, 0.25));

  run.glyphs = {
      {.glyphIndex = 10,
       .xPosition = 100,
       .yPosition = 20,
       .xAdvance = 10,
       .rotateDegrees = 90,
       .cluster = 0},
      {.glyphIndex = 11,
       .xPosition = 100,
       .yPosition = 10,
       .xAdvance = 6,
       .rotateDegrees = 90,
       .cluster = 0},
  };
  marks.clear();
  work = Path::kMaximumGeometryQueryWork;
  EmitTextEmphasisPaths(run, emp, "\xE0\xA4\x95\xE0\xA4\xBF", 20.0f, engine, work,
                        [&](const Path& p) { marks.push_back(p); });
  ASSERT_THAT(marks, testing::SizeIs(1));
  const Box2d reversedBounds = marks[0].bounds();
  EXPECT_THAT((reversedBounds.topLeft.y + reversedBounds.bottomRight.y) * 0.5,
              testing::DoubleNear(20.0, 0.25));
}

TEST(TextEmphasis, CrossSpanDevanagariGraphemeAggregatesBeforeEmit) {
  SVGDocument doc = DecorationDocument("<text font-size='20'>X</text>");
  auto& registry = doc.registry();
  auto& fonts = registry.ctx().get<FontManager>();
  auto& engine = registry.ctx().get<TextEngine>();

  components::ComputedTextComponent::TextSpan s0;
  s0.text = RcString("\xE0\xA4\xA8\xE0\xA4\xAE\xE0\xA4\xB8");  // नमस (9 bytes)
  s0.start = 0;
  s0.end = 9;
  s0.emphasis = components::ResolvedTextEmphasis{{TextEmphasisStyle::Kind::FilledDot, RcString()},
                                                 css::RGBA::RGB(0, 0, 255),
                                                 TextEmphasisPosition{}};
  components::ComputedTextComponent::TextSpan s1;
  s1.text = RcString("\xE0\xA5\x8D\xE0\xA4\xA4\xE0\xA5\x87");  // ्ते (9 bytes)
  s1.start = 0;
  s1.end = 9;
  s1.emphasis = s0.emphasis;
  const std::array<components::ComputedTextComponent::TextSpan, 2> spans{s0, s1};

  TextRun r0;
  r0.font = fonts.defaultFont();
  r0.writingMode = WritingMode::HorizontalTb;
  r0.glyphs = {
      {.glyphIndex = 10, .xPosition = 0, .yPosition = 40, .xAdvance = 10, .cluster = 0},
      {.glyphIndex = 11, .xPosition = 10, .yPosition = 40, .xAdvance = 10, .cluster = 3},
      {.glyphIndex = 12, .xPosition = 20, .yPosition = 40, .xAdvance = 10, .cluster = 6},
  };
  TextRun r1;
  r1.font = fonts.defaultFont();
  r1.writingMode = WritingMode::HorizontalTb;
  r1.shapedWithPreviousRun = true;
  r1.glyphs = {
      {.glyphIndex = 13, .xPosition = 30, .yPosition = 40, .xAdvance = 14, .cluster = 3},
  };
  const std::array<TextRun, 2> runs{r0, r1};

  CrossSpanEmphasisCache cache;
  std::vector<Path> marks;
  std::size_t work = Path::kMaximumGeometryQueryWork;
  for (std::size_t i = 0; i < runs.size(); ++i) {
    EmitCachedTextEmphasisPaths(
        runs, spans, i, *spans[i].emphasis, 20.0f, engine, work,
        [&](const Path& p) { marks.push_back(p); }, cache);
  }
  ASSERT_THAT(marks, testing::SizeIs(3));
  const Box2d lastMark = marks[2].bounds();
  EXPECT_THAT((lastMark.topLeft.x + lastMark.bottomRight.x) * 0.5, testing::DoubleNear(32.0, 0.25));
}

TEST(TextEmphasis, MeasureTextEmphasisPaddingCachesAndSharesWorkBudget) {
  class CountingBackend final : public tests::DecorationBackend {
  public:
    explicit CountingBackend(int& calls) : calls_(calls) {}
    using tests::DecorationBackend::shapeRun;
    ShapedRun shapeRun(FontHandle, float, std::string_view, size_t, size_t, bool, FontVariant,
                       bool) const override {
      ++calls_;
      ShapedRun run;
      run.glyphs.push_back({.glyphIndex = 10, .xAdvance = 80, .cluster = 0});
      return run;
    }

  private:
    int& calls_;
  };
  int calls = 0;
  SVGDocument doc = DecorationDocument("<text font-size='20'>X</text>");
  auto& registry = doc.registry();
  auto& fonts = registry.ctx().get<FontManager>();
  registry.ctx().erase<TextEngine>();
  registry.ctx().emplace<TextEngine>(fonts, registry, std::make_unique<CountingBackend>(calls));
  auto& engine = registry.ctx().get<TextEngine>();
  const FontHandle font = fonts.defaultFont();
  EmphasisPaddingCache cache;
  const TextEmphasisStyle styleA{TextEmphasisStyle::Kind::String, RcString("A")};
  const TextEmphasisStyle styleB{TextEmphasisStyle::Kind::String, RcString("B")};
  const double first =
      MeasureTextEmphasisPadding(styleA, 20.0, font, engine, nullptr, {}, nullptr, {}, &cache);
  const double second =
      MeasureTextEmphasisPadding(styleA, 20.0, font, engine, nullptr, {}, nullptr, {}, &cache);
  EXPECT_EQ(first, second);
  EXPECT_EQ(calls, 1);
  cache.remainingWork = 0;
  const double exhausted =
      MeasureTextEmphasisPadding(styleB, 20.0, font, engine, nullptr, {}, nullptr, {}, &cache);
  EXPECT_DOUBLE_EQ(exhausted, 20.0 * 1.4);
  EXPECT_EQ(calls, 1);
}

TEST(TextEmphasis, MeasureTextEmphasisPaddingIncludesWideCustomMark) {
  class WideMarkBackend final : public tests::DecorationBackend {
  public:
    using tests::DecorationBackend::glyphOutline;
    Path glyphOutline(FontHandle, int, float, bool) const override {
      return PathBuilder().addRect(Box2d::FromXYWH(0, -10, 120, 10)).build();
    }
    ShapedRun shapeRun(FontHandle, float, std::string_view, size_t, size_t, bool, FontVariant,
                       bool) const override {
      ShapedRun run;
      run.glyphs.push_back({.glyphIndex = 10, .xAdvance = 120, .cluster = 0});
      return run;
    }
  };
  SVGDocument doc = DecorationDocument("<text font-size='20'>X</text>");
  auto& registry = doc.registry();
  auto& fonts = registry.ctx().get<FontManager>();
  registry.ctx().erase<TextEngine>();
  registry.ctx().emplace<TextEngine>(fonts, registry, std::make_unique<WideMarkBackend>());
  auto& engine = registry.ctx().get<TextEngine>();

  const TextEmphasisStyle custom{TextEmphasisStyle::Kind::String, RcString("W")};
  const double pad = MeasureTextEmphasisPadding(custom, 20.0, fonts.defaultFont(), engine);
  EXPECT_THAT(pad, testing::Ge(20.0 * 1.4 + 60.0));
}

TEST(TextUnderlineOffsetAndPosition, SidewaysLrUnderMapsToRightSide) {
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(
          "<text x='50' y='20' font-size='20' fill='red' text-anchor='end' "
          "style='writing-mode:sideways-lr;text-decoration:underline;"
          "text-decoration-thickness:2px;text-underline-position:under'>XX</text>"),
      RenderDecorationScene("<g transform='matrix(0 -1 1 0 50 20)'>"
                            "<rect x='-20' y='4' width='20' height='2' fill='red'/>"
                            "<rect x='-20' y='-2' width='1' height='2' fill='red'/>"
                            "<rect x='-10' y='-2' width='1' height='2' fill='red'/></g>"),
      "underline_position_sideways_lr_under", editor::tests::PixelmatchIdentityParams());
}

TEST(TextUnderlineOffsetAndPosition, VerticalRightSwapsOverlineToOppositeSide) {
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(
          "<text x='50' y='20' font-size='20' fill='red' "
          "style='writing-mode:sideways-rl;text-decoration:underline overline;"
          "text-decoration-thickness:2px;text-underline-position:right'>XX</text>"),
      RenderDecorationScene("<g transform='matrix(0 1 -1 0 50 20)'>"
                            "<rect x='0' y='-18' width='20' height='2' fill='red'/>"
                            "<rect x='0' y='7' width='20' height='2' fill='red'/>"
                            "<rect x='0' y='-2' width='1' height='2' fill='red'/>"
                            "<rect x='10' y='-2' width='1' height='2' fill='red'/></g>"),
      "vertical_right_swaps_overline", editor::tests::PixelmatchIdentityParams());
}

TEST(TextUnderlineOffsetAndPosition, VerticalRightDoubleUnderlineExpandsOutward) {
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(
          "<text x='50' y='20' font-size='20' fill='red' "
          "style='writing-mode:sideways-rl;text-decoration:underline double;"
          "text-decoration-thickness:2px;text-underline-position:right'>XX</text>"),
      RenderDecorationScene("<g transform='matrix(0 1 -1 0 50 20)'>"
                            "<rect x='0' y='-18' width='20' height='2' fill='red'/>"
                            "<rect x='0' y='-22' width='20' height='2' fill='red'/>"
                            "<rect x='0' y='-2' width='1' height='2' fill='red'/>"
                            "<rect x='10' y='-2' width='1' height='2' fill='red'/></g>"),
      "vertical_right_double_underline", editor::tests::PixelmatchIdentityParams());
}

TEST(TextEmphasis, UnicodeCategoriesAndLigatureUnits) {
  auto doc = DecorationDocument("<text font-size='20'>X</text>");
  auto& engine = doc.registry().ctx().get<TextEngine>();
  TextRun run;
  run.font = doc.registry().ctx().get<FontManager>().defaultFont();
  run.writingMode = WritingMode::HorizontalTb;
  components::ResolvedTextEmphasis emp;
  emp.style = {TextEmphasisStyle::Kind::FilledDot, {}};
  emp.color = css::RGBA::RGB(0, 0, 255);

  // `・` (U+30FB) and `؟` (U+061F) are skipped; `＋` (U+FF0B), `％` (U+FF05), `＃` (U+FF03) kept.
  const std::string_view unicodeText = "\xE3\x83\xBB\xD8\x9F\xEF\xBC\x8B\xEF\xBC\x85\xEF\xBC\x83";
  run.glyphs = {
      {.glyphIndex = 3, .xPosition = 0, .yPosition = 40, .xAdvance = 10, .cluster = 0},
      {.glyphIndex = 3, .xPosition = 10, .yPosition = 40, .xAdvance = 10, .cluster = 3},
      {.glyphIndex = 3, .xPosition = 20, .yPosition = 40, .xAdvance = 10, .cluster = 5},
      {.glyphIndex = 3, .xPosition = 30, .yPosition = 40, .xAdvance = 10, .cluster = 8},
      {.glyphIndex = 3, .xPosition = 40, .yPosition = 40, .xAdvance = 10, .cluster = 11},
  };
  std::vector<Path> marks;
  std::size_t work = Path::kMaximumGeometryQueryWork;
  EmitTextEmphasisPaths(run, emp, unicodeText, 20.0f, engine, work,
                        [&](const Path& p) { marks.push_back(p); });
  EXPECT_THAT(marks, testing::SizeIs(3));

  // One ligature glyph covering "fi" emits two marks (25% and 75% advance); "e\u0301" emits one.
  marks.clear();
  work = Path::kMaximumGeometryQueryWork;
  run.glyphs = {
      {.glyphIndex = 3, .xPosition = 0, .yPosition = 40, .xAdvance = 20, .cluster = 0},
      {.glyphIndex = 3, .xPosition = 20, .yPosition = 40, .xAdvance = 10, .cluster = 2},
  };
  EmitTextEmphasisPaths(run, emp, "fie\xCC\x81", 20.0f, engine, work,
                        [&](const Path& p) { marks.push_back(p); });
  ASSERT_THAT(marks, testing::SizeIs(3));
  const auto centerX = [](const Path& mark) {
    const Box2d b = mark.bounds();
    return (b.topLeft.x + b.bottomRight.x) * 0.5;
  };
  EXPECT_THAT(centerX(marks[0]), testing::DoubleNear(5.0, 0.5));
  EXPECT_THAT(centerX(marks[1]), testing::DoubleNear(15.0, 0.5));
  EXPECT_THAT(centerX(marks[2]), testing::DoubleNear(25.0, 0.5));

  // Emoji modifier sequence (U+1F44D U+1F3FD) shaped as one glyph emits one centered mark.
  marks.clear();
  work = Path::kMaximumGeometryQueryWork;
  run.glyphs = {
      {.glyphIndex = 3, .xPosition = 0, .yPosition = 40, .xAdvance = 20, .cluster = 0},
  };
  EmitTextEmphasisPaths(run, emp, "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD", 20.0f, engine, work,
                        [&](const Path& p) { marks.push_back(p); });
  ASSERT_THAT(marks, testing::SizeIs(1));
  EXPECT_THAT(centerX(marks[0]), testing::DoubleNear(10.0, 0.5));

  // Multi-glyph single grapheme (Devanagari U+0915 U+093F) emits one centered mark in either order.
  for (const bool reversed : {false, true}) {
    marks.clear();
    work = Path::kMaximumGeometryQueryWork;
    const TextGlyph first{
        .glyphIndex = 3, .xPosition = 0, .yPosition = 40, .xAdvance = 6, .cluster = 0};
    const TextGlyph second{
        .glyphIndex = 3, .xPosition = 6, .yPosition = 40, .xAdvance = 8, .cluster = 0};
    run.glyphs =
        reversed ? std::vector<TextGlyph>{second, first} : std::vector<TextGlyph>{first, second};
    EmitTextEmphasisPaths(run, emp, "\xE0\xA4\x95\xE0\xA4\xBF", 20.0f, engine, work,
                          [&](const Path& p) { marks.push_back(p); });
    ASSERT_THAT(marks, testing::SizeIs(1));
    EXPECT_THAT(centerX(marks[0]), testing::DoubleNear(7.0, 0.5));
  }

  // Split-cluster single grapheme (basic backend byte-offset clusters 0 and 3 for U+0915 U+093F)
  // emits one centered mark across both glyphs in either order.
  for (const bool reversed : {false, true}) {
    marks.clear();
    work = Path::kMaximumGeometryQueryWork;
    const TextGlyph first{
        .glyphIndex = 3, .xPosition = 0, .yPosition = 40, .xAdvance = 7.62, .cluster = 0};
    const TextGlyph second{
        .glyphIndex = 4, .xPosition = 7.62, .yPosition = 40, .xAdvance = 2.59, .cluster = 3};
    run.glyphs =
        reversed ? std::vector<TextGlyph>{second, first} : std::vector<TextGlyph>{first, second};
    EmitTextEmphasisPaths(run, emp, "\xE0\xA4\x95\xE0\xA4\xBF", 20.0f, engine, work,
                          [&](const Path& p) { marks.push_back(p); });
    ASSERT_THAT(marks, testing::SizeIs(1));
    EXPECT_THAT(centerX(marks[0]), testing::DoubleNear(5.105, 0.5));
  }

  // Ligature glyph plus zero-advance combining glyph at cluster 0 ("fi\u0305") emits two marks.
  marks.clear();
  work = Path::kMaximumGeometryQueryWork;
  run.glyphs = {
      {.glyphIndex = 3, .xPosition = 0, .yPosition = 40, .xAdvance = 20, .cluster = 0},
      {.glyphIndex = 4, .xPosition = 10, .yPosition = 40, .xAdvance = 0, .cluster = 0},
  };
  EmitTextEmphasisPaths(run, emp, "fi\xCC\x85", 20.0f, engine, work,
                        [&](const Path& p) { marks.push_back(p); });
  ASSERT_THAT(marks, testing::SizeIs(2));
  EXPECT_THAT(centerX(marks[0]), testing::DoubleNear(5.0, 0.5));
  EXPECT_THAT(centerX(marks[1]), testing::DoubleNear(15.0, 0.5));

  // Sideways-lr multi-glyph cluster with negative advances unions normalized intervals.
  run.writingMode = WritingMode::SidewaysLr;
  for (const bool reversed : {false, true}) {
    marks.clear();
    work = Path::kMaximumGeometryQueryWork;
    const TextGlyph first{
        .glyphIndex = 3, .xPosition = 40, .yPosition = 60, .yAdvance = -10.36, .cluster = 0};
    const TextGlyph second{
        .glyphIndex = 3, .xPosition = 40, .yPosition = 49.64, .yAdvance = -10.06, .cluster = 0};
    run.glyphs =
        reversed ? std::vector<TextGlyph>{second, first} : std::vector<TextGlyph>{first, second};
    EmitTextEmphasisPaths(run, emp, "\xE0\xA4\x95\xE0\xA4\xBF", 20.0f, engine, work,
                          [&](const Path& p) { marks.push_back(p); });
    ASSERT_THAT(marks, testing::SizeIs(1));
    const Box2d b = marks[0].bounds();
    EXPECT_THAT((b.topLeft.y + b.bottomRight.y) * 0.5, testing::DoubleNear(49.79, 0.5));
  }
}

TEST(TextEmphasis, CrossSpanEmphasisTextUsesCombinedSourceAndExternalBoundaries) {
  auto doc = DecorationDocument("<text font-size='20'>X</text>");
  auto& engine = doc.registry().ctx().get<TextEngine>();
  const FontHandle font = doc.registry().ctx().get<FontManager>().defaultFont();
  ASSERT_THAT(static_cast<bool>(font), testing::IsTrue());
  components::ResolvedTextEmphasis emp;
  emp.style.kind = TextEmphasisStyle::Kind::FilledDot;
  emp.color = css::RGBA::RGB(0, 0, 255);
  auto makeSpan = [](const char* text) {
    components::ComputedTextComponent::TextSpan span;
    span.text = RcString(text);
    span.start = 0;
    span.end = std::string_view(text).size();
    span.emphasis = components::ResolvedTextEmphasis{};
    return span;
  };
  const auto centerX = [](const Path& p) {
    const Box2d b = p.bounds();
    return (b.topLeft.x + b.bottomRight.x) * 0.5;
  };

  // Ligated cross-span pair ("f" + "i") merged into run 0 emits two marks from combined "fi".
  std::vector<TextRun> ligatedRuns(2);
  ligatedRuns[0].font = font;
  ligatedRuns[0].glyphs = {
      {.glyphIndex = 3, .xPosition = 0, .yPosition = 40, .xAdvance = 20, .cluster = 0}};
  ligatedRuns[1].font = font;
  ligatedRuns[1].shapedWithPreviousRun = true;
  const std::vector<components::ComputedTextComponent::TextSpan> ligatedSpans = {makeSpan("f"),
                                                                                 makeSpan("i")};
  std::string buffer;
  std::vector<std::size_t> external;
  const std::string_view combinedFi =
      ResolveCrossSpanEmphasisText(ligatedRuns, ligatedSpans, 0, buffer, external);
  EXPECT_THAT(combinedFi, testing::Eq("fi"));
  EXPECT_THAT(external, testing::IsEmpty());
  std::vector<Path> marks;
  std::size_t work = Path::kMaximumGeometryQueryWork;
  EmitTextEmphasisPaths(
      ligatedRuns[0], emp, combinedFi, 20.0f, engine, work,
      [&](const Path& p) { marks.push_back(p); }, nullptr, {}, {}, external);
  ASSERT_THAT(marks, testing::SizeIs(2));
  EXPECT_THAT(centerX(marks[0]), testing::DoubleNear(5.0, 0.5));
  EXPECT_THAT(centerX(marks[1]), testing::DoubleNear(15.0, 0.5));

  // Unligated cross-span pair ("a" + "b") bounds run 0 via externalClusterBounds={1} (1 mark each).
  std::vector<TextRun> splitRuns(2);
  splitRuns[0].font = font;
  splitRuns[0].glyphs = {
      {.glyphIndex = 3, .xPosition = 0, .yPosition = 40, .xAdvance = 10, .cluster = 0}};
  splitRuns[1].font = font;
  splitRuns[1].shapedWithPreviousRun = true;
  splitRuns[1].glyphs = {
      {.glyphIndex = 4, .xPosition = 10, .yPosition = 40, .xAdvance = 10, .cluster = 0}};
  const std::vector<components::ComputedTextComponent::TextSpan> splitSpans = {makeSpan("a"),
                                                                               makeSpan("b")};
  const std::string_view combinedAb =
      ResolveCrossSpanEmphasisText(splitRuns, splitSpans, 0, buffer, external);
  EXPECT_THAT(combinedAb, testing::Eq("ab"));
  EXPECT_THAT(external, testing::ElementsAre(1u));
  marks.clear();
  work = Path::kMaximumGeometryQueryWork;
  EmitTextEmphasisPaths(
      splitRuns[0], emp, combinedAb, 20.0f, engine, work,
      [&](const Path& p) { marks.push_back(p); }, nullptr, {}, {}, external);
  ASSERT_THAT(marks, testing::SizeIs(1));
  EXPECT_THAT(centerX(marks[0]), testing::DoubleNear(5.0, 0.5));

  // Unligated combining mark split across spans ("a" + U+0301) emits zero duplicate marks on run 1.
  const std::vector<components::ComputedTextComponent::TextSpan> combiningSpans = {
      makeSpan("a"), makeSpan("\u0301")};
  std::size_t baseOffset = 0;
  const std::string_view combinedMark =
      ResolveCrossSpanEmphasisText(splitRuns, combiningSpans, 1, buffer, external, &baseOffset);
  EXPECT_THAT(combinedMark, testing::Eq("a\u0301"));
  EXPECT_THAT(baseOffset, testing::Eq(1u));
  EXPECT_THAT(external, testing::ElementsAre(0u));
  marks.clear();
  work = Path::kMaximumGeometryQueryWork;
  EmitTextEmphasisPaths(
      splitRuns[1], emp, combinedMark, 20.0f, engine, work,
      [&](const Path& p) { marks.push_back(p); }, nullptr, {}, {}, external, baseOffset);
  EXPECT_THAT(marks, testing::IsEmpty());

  // Reusing CrossSpanEmphasisCache across both runs of a chain emits 1 mark on run 0 and 0 on 1.
  CrossSpanEmphasisCache cache;
  marks.clear();
  work = Path::kMaximumGeometryQueryWork;
  EmitCachedTextEmphasisPaths(
      splitRuns, combiningSpans, 0, emp, 20.0f, engine, work,
      [&](const Path& p) { marks.push_back(p); }, cache);
  EXPECT_THAT(marks, testing::SizeIs(1));
  const auto* cachedPtr = cache.data.get();
  marks.clear();
  work = Path::kMaximumGeometryQueryWork;
  EmitCachedTextEmphasisPaths(
      splitRuns, combiningSpans, 1, emp, 20.0f, engine, work,
      [&](const Path& p) { marks.push_back(p); }, cache);
  EXPECT_THAT(cache.data.get(), testing::Eq(cachedPtr));
  EXPECT_THAT(marks, testing::IsEmpty());
}

TEST(TextShadow, MaskedPrepareTextDrawGeometrySkipsUnlinkedRuns) {
  auto doc = DecorationDocument("<text font-size='20'>X</text>");
  auto& engine = doc.registry().ctx().get<TextEngine>();
  const FontHandle font = doc.registry().ctx().get<FontManager>().defaultFont();
  ASSERT_THAT(static_cast<bool>(font), testing::IsTrue());
  components::ComputedTextComponent text;
  auto makeSpan = [](const char* value) {
    components::ComputedTextComponent::TextSpan span;
    span.text = RcString(value);
    span.start = 0;
    span.end = std::string_view(value).size();
    return span;
  };
  text.spans = {makeSpan("a"), makeSpan("b"), makeSpan("c")};
  auto prepared = std::make_shared<PreparedTextDraw>();
  prepared->runs.resize(3);
  prepared->runs[0].font = font;
  prepared->runs[0].glyphs = {{.glyphIndex = 3, .xAdvance = 10, .cluster = 0}};
  prepared->runs[1].font = font;
  prepared->runs[1].shapedWithPreviousRun = true;
  prepared->runs[1].glyphs = {{.glyphIndex = 4, .xAdvance = 10, .cluster = 0}};
  prepared->runs[2].font = font;
  prepared->runs[2].glyphs = {{.glyphIndex = 5, .xAdvance = 10, .cluster = 0}};
  const std::array<std::uint8_t, 3> mask = {1, 0, 0};
  TextParams params;
  params.preparedTextDraw = prepared;
  params.spanDrawMask = mask;
  const TextDrawGeometry geom = PrepareTextDrawGeometry(doc.registry(), text, params, engine);
  ASSERT_THAT(geom.runs, testing::SizeIs(3));
  EXPECT_THAT(geom.runs[0].glyphs, testing::SizeIs(1));
  EXPECT_THAT(geom.runs[1].glyphs, testing::SizeIs(1));
  EXPECT_THAT(geom.runs[2].glyphs, testing::IsEmpty());

  const std::array<std::uint8_t, 3> middleMask = {0, 1, 0};
  params.spanDrawMask = middleMask;
  const TextDrawGeometry middleGeom = PrepareTextDrawGeometry(doc.registry(), text, params, engine);
  ASSERT_THAT(middleGeom.runs, testing::SizeIs(3));
  EXPECT_THAT(middleGeom.runs[0].glyphs, testing::SizeIs(1));
  EXPECT_THAT(middleGeom.runs[1].glyphs, testing::SizeIs(1));
  EXPECT_THAT(middleGeom.runs[2].glyphs, testing::IsEmpty());
}

TEST(TextEmphasis, PaintsBeneathLineThrough) {
  const RendererBitmap bitmap = RenderDecorationScene(
      "<text x='10' y='40' font-size='20' fill='red' style='text-decoration:line-through;"
      "text-decoration-thickness:80px;text-emphasis:filled dot blue'>XX</text>");
  // At the center of the over-positioned emphasis dot, red line-through must cover blue emphasis.
  const RendererBitmap strikeOnly = RenderDecorationScene(
      "<text x='10' y='40' font-size='20' fill='red' style='text-decoration:line-through;"
      "text-decoration-thickness:80px'>XX</text>");
  editor::tests::CompareBitmapToBitmap(bitmap, strikeOnly, "emphasis_beneath_line_through",
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(TextShadow, TransparentFillStillCastsOpaqueShadow) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='40' font-size='20' fill='rgba(255,0,0,0)' "
                            "style='text-shadow:4px 5px 0 blue'>XX</text>"),
      RenderDecorationScene("<rect x='14' y='43' width='1' height='2' fill='blue'/>"
                            "<rect x='24' y='43' width='1' height='2' fill='blue'/>"),
      "text_shadow_transparent_fill", editor::tests::PixelmatchIdentityParams());
}

TEST(TextShadow, ResolvesLineHeightUnitAgainstElementMetrics) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='20' font-size='20' fill='red' "
                            "style='line-height:50px;text-shadow:1lh 0 0 blue'>X"
                            "<tspan style='line-height:100px'>X</tspan></text>"),
      RenderDecorationScene("<rect x='60' y='18' width='1' height='2' fill='blue'/>"
                            "<rect x='70' y='18' width='1' height='2' fill='blue'/>"
                            "<rect x='10' y='18' width='1' height='2' fill='red'/>"
                            "<rect x='20' y='18' width='1' height='2' fill='red'/>"),
      "text_shadow_lh_unit", editor::tests::PixelmatchIdentityParams());
}

TEST(TextShadow, SupportsViewportAndChUnits) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='20' font-size='20' fill='red' "
                            "style='text-shadow:10vw 0 0 blue'>XX</text>"),
      RenderDecorationScene("<rect x='20' y='18' width='1' height='2' fill='blue'/>"
                            "<rect x='30' y='18' width='1' height='2' fill='blue'/>"
                            "<rect x='10' y='18' width='1' height='2' fill='red'/>"
                            "<rect x='20' y='18' width='1' height='2' fill='red'/>"),
      "text_shadow_vw_unit", editor::tests::PixelmatchIdentityParams());
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene("<text x='10' y='20' font-size='20' fill='red' "
                            "style='text-shadow:1ch 0 0 blue'>XX</text>"),
      RenderDecorationScene("<text x='10' y='20' font-size='20' fill='red' "
                            "style='text-shadow:calc(1ch) 0 0 blue'>XX</text>"),
      "text_shadow_ch_matches_calc", editor::tests::PixelmatchIdentityParams());
}

TEST(TextShadow, AncestorLargeDecorationDoesNotClipShadow) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  editor::tests::CompareBitmapToBitmap(
      RenderDecorationScene(
          "<text x='10' y='20' font-size='10' fill='red'>"
          "<tspan font-size='200' style='text-decoration:underline;text-decoration-thickness:2px'>"
          "<tspan font-size='10' style='text-shadow:4px 5px 0 blue'>XX</tspan></tspan></text>"),
      RenderDecorationScene("<rect x='14' y='44' width='20' height='2' fill='blue'/>"
                            "<rect x='14' y='23' width='1' height='2' fill='blue'/>"
                            "<rect x='24' y='23' width='1' height='2' fill='blue'/>"
                            "<rect x='10' y='39' width='20' height='2' fill='red'/>"
                            "<rect x='10' y='18' width='1' height='2' fill='red'/>"
                            "<rect x='20' y='18' width='1' height='2' fill='red'/>"),
      "text_shadow_large_ancestor_decoration", editor::tests::PixelmatchIdentityParams());
}

}  // namespace
}  // namespace donner::svg
