/// @file
/// Paint servers on text decorations. SVG 2 (section 11.11) paints a decoration with the fill and
/// stroke of the element that declares it, so a gradient there paints the lines as it paints that
/// element's glyphs: an objectBoundingBox gradient maps onto the text element's bounding box, not
/// onto the line's own box. Each scene is compared with a scene of `<rect>` bands painted with the
/// equivalent userSpaceOnUse gradient, on the same renderer.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/renderer/tests/DecorationTestScene.h"
#include "donner/svg/renderer/tests/RendererTestBackend.h"
#include "donner/svg/renderer/tests/RgbaTestMatchers.h"

namespace donner::svg {
namespace {

using tests::RenderDecorationScene;

// Every scene sets its text at x=10 and baseline y=40 with font-size 20 and an 8px decoration
// thickness, so with the decoration test backend the glyph cells span y from 24 to 44, each
// glyph advances 10px and draws a 1x2 rectangle at its origin, and the bands below cover whole
// pixels.
constexpr std::string_view kDecorated = "font-size='20' style='text-decoration-thickness:8px";

/// The top of each decoration band at baseline 40.
constexpr int kUnderlineTop = 38;
constexpr int kOverlineTop = 20;
constexpr int kLineThroughTop = 30;

/// An objectBoundingBox gradient `#box` and a userSpaceOnUse gradient `#user` with the same stops;
/// \p boxAttributes and \p userAttributes position each one.
std::string Gradients(std::string_view boxAttributes, std::string_view userAttributes) {
  constexpr std::string_view kStops =
      "<stop stop-color='#e02020'/><stop offset='1' stop-color='#2040e0'/>";
  return "<defs><linearGradient id='box' " + std::string(boxAttributes) + ">" +
         std::string(kStops) + "</linearGradient><linearGradient id='user' " +
         "gradientUnits='userSpaceOnUse' " + std::string(userAttributes) + ">" +
         std::string(kStops) + "</linearGradient></defs>";
}

/// A horizontal gradient across the text box from x=10 to \p textRight.
std::string HorizontalGradients(int textRight) {
  return Gradients("", "x1='10' x2='" + std::to_string(textRight) + "' y1='0' y2='0'");
}

/// A decoration band of the 8px thickness, \p width wide, at \p x and \p top.
std::string Band(int x, int top, int width, std::string_view paint) {
  return "<rect x='" + std::to_string(x) + "' y='" + std::to_string(top) + "' width='" +
         std::to_string(width) + "' height='8' " + std::string(paint) + "/>";
}

/// The glyph rectangles of \p count glyphs starting at \p x.
std::string Glyphs(int x, int count, std::string_view paint) {
  std::string result;
  for (int index = 0; index < count; ++index) {
    result += "<rect x='" + std::to_string(x + 10 * index) + "' y='38' width='1' height='2' " +
              std::string(paint) + "/>";
  }
  return result;
}

/// Fails unless \p bitmap has a visible pixel, so a comparison of two empty renders cannot pass.
void ExpectVisible(const RendererBitmap& bitmap, std::string_view label) {
  EXPECT_THAT(test::CountNonTransparentPixels(bitmap), testing::Gt(0u)) << label;
}

/// Renders \p actual and \p expected and requires them to be identical and visible.
void ExpectSceneMatches(std::string_view actual, std::string_view expected,
                        std::string_view label) {
  const RendererBitmap expectedBitmap = RenderDecorationScene(expected);
  ExpectVisible(expectedBitmap, label);
  editor::tests::CompareBitmapToBitmap(RenderDecorationScene(actual), expectedBitmap, label,
                                       editor::tests::PixelmatchIdentityParams());
}

TEST(TextDecorationPaintServer, GradientFillPaintsEachLineAcrossTheTextBox) {
  struct Line {
    std::string_view name;
    int top;
    bool beneathText;
  };
  constexpr Line kLines[] = {
      {"underline", kUnderlineTop, true},
      {"overline", kOverlineTop, true},
      {"line-through", kLineThroughTop, false},
  };
  constexpr std::string_view kPaint = "fill='url(#user)'";
  for (const Line& line : kLines) {
    SCOPED_TRACE(line.name);
    const std::string band = Band(10, line.top, 20, kPaint);
    const std::string glyphs = Glyphs(10, 2, kPaint);
    ExpectSceneMatches(HorizontalGradients(30) + "<text x='10' y='40' fill='url(#box)' " +
                           std::string(kDecorated) +
                           ";text-decoration-line:" + std::string(line.name) + "'>XX</text>",
                       HorizontalGradients(30) + (line.beneathText ? band + glyphs : glyphs + band),
                       line.name);
  }
}

TEST(TextDecorationPaintServer, GradientFillPaintsAllThreeLines) {
  // Each line comes from its own element, which keeps every band at its own position, and each
  // element paints with the gradient its fill inherits.
  constexpr std::string_view kPaint = "fill='url(#user)'";
  constexpr std::string_view kThickness = "text-decoration-thickness:8px";
  ExpectSceneMatches(
      HorizontalGradients(30) + "<text x='10' y='40' fill='url(#box)' " + std::string(kDecorated) +
          ";text-decoration-line:underline'><tspan style='text-decoration-line:overline;" +
          std::string(kThickness) + "'><tspan style='text-decoration-line:line-through;" +
          std::string(kThickness) + "'>XX</tspan></tspan></text>",
      HorizontalGradients(30) + Band(10, kUnderlineTop, 20, kPaint) +
          Band(10, kOverlineTop, 20, kPaint) + Glyphs(10, 2, kPaint) +
          Band(10, kLineThroughTop, 20, kPaint),
      "all_lines");
}

TEST(TextDecorationPaintServer, GradientStrokeOutlinesTheLine) {
  constexpr std::string_view kPaint = "fill='none' stroke='url(#user)' stroke-width='2'";
  ExpectSceneMatches(
      HorizontalGradients(30) +
          "<text x='10' y='40' fill='none' stroke='url(#box)' stroke-width='2' " +
          std::string(kDecorated) + ";text-decoration-line:underline'>XX</text>",
      HorizontalGradients(30) + Band(10, kUnderlineTop, 20, kPaint) + Glyphs(10, 2, kPaint),
      "stroke");
}

TEST(TextDecorationPaintServer, UserSpaceGradientKeepsItsCoordinates) {
  const std::string gradient =
      "<defs><linearGradient id='g' gradientUnits='userSpaceOnUse' x1='0' x2='100' y1='0' "
      "y2='0'><stop stop-color='#20a040'/><stop offset='1' stop-color='#a020a0'/>"
      "</linearGradient></defs>";
  constexpr std::string_view kPaint = "fill='url(#g)' stroke='url(#g)' stroke-width='2'";
  ExpectSceneMatches(gradient + "<text x='10' y='40' " + std::string(kPaint) + " " +
                         std::string(kDecorated) + ";text-decoration-line:underline'>XX</text>",
                     gradient + Band(10, kUnderlineTop, 20, kPaint) + Glyphs(10, 2, kPaint),
                     "user_space");
}

TEST(TextDecorationPaintServer, GradientTransformAppliesInTheTextBox) {
  // The text box is 20x20 at (10, 24), so its unit square maps through matrix(20 0 0 20 10 24).
  const std::string gradients =
      Gradients("gradientTransform='rotate(30 0.5 0.5)'",
                "x1='0' x2='1' y1='0' y2='0' gradientTransform='matrix(20 0 0 20 10 24) "
                "rotate(30 0.5 0.5)'");
  constexpr std::string_view kPaint = "fill='url(#user)'";
  ExpectSceneMatches(gradients + "<text x='10' y='40' fill='url(#box)' " + std::string(kDecorated) +
                         ";text-decoration-line:underline'>XX</text>",
                     gradients + Band(10, kUnderlineTop, 20, kPaint) + Glyphs(10, 2, kPaint),
                     "gradient_transform");
}

TEST(TextDecorationPaintServer, SpanDecorationMapsOntoTheTextBoxNotItsLine) {
  // The span's underline covers x from 30 to 50, while the text box spans x from 10 to 50 and y
  // from 24 to 44, so a gradient mapped onto the line's own box paints different colors, for a
  // fill and for a stroke.
  struct Case {
    std::string_view label;
    std::string gradients;
    std::string_view spanPaint;
    std::string_view referencePaint;
  };
  const Case kCases[] = {
      {"horizontal", HorizontalGradients(50), "fill='url(#box)'", "fill='url(#user)'"},
      {"vertical", Gradients("x2='0' y2='1'", "x1='0' x2='0' y1='24' y2='44'"), "fill='url(#box)'",
       "fill='url(#user)'"},
      {"horizontal_stroke", HorizontalGradients(50),
       "fill='none' stroke='url(#box)' stroke-width='2'",
       "fill='none' stroke='url(#user)' stroke-width='2'"},
  };
  for (const Case& testCase : kCases) {
    SCOPED_TRACE(testCase.label);
    ExpectSceneMatches(testCase.gradients +
                           "<text x='10' y='40' font-size='20' fill='black'>XX<tspan " +
                           std::string(testCase.spanPaint) +
                           " style='text-decoration:underline;"
                           "text-decoration-thickness:8px'>XX</tspan></text>",
                       testCase.gradients + Glyphs(10, 2, "fill='black'") +
                           Band(30, kUnderlineTop, 20, testCase.referencePaint) +
                           Glyphs(30, 2, testCase.referencePaint),
                       testCase.label);
  }
}

TEST(TextDecorationPaintServer, PaintAndSpanOpacityApply) {
  struct Case {
    std::string_view label;
    std::string_view textPaint;
    std::string_view content;
    std::string_view referencePaint;
    std::string_view referenceGroup;
  };
  // A span's `opacity` multiplies each paint drawn over the span, its lines included, so the
  // reference repeats it on each band and glyph; the text element's own `opacity` is a group.
  constexpr Case kCases[] = {
      {"fill_opacity", "fill='url(#box)' fill-opacity='0.5'", "XX",
       "fill='url(#user)' fill-opacity='0.5'", ""},
      {"stroke_opacity", "fill='none' stroke='url(#box)' stroke-width='2' stroke-opacity='0.5'",
       "XX", "fill='none' stroke='url(#user)' stroke-width='2' stroke-opacity='0.5'", ""},
      {"span_opacity", "fill='url(#box)'", "<tspan opacity='0.5'>XX</tspan>",
       "fill='url(#user)' fill-opacity='0.5'", ""},
      {"text_opacity", "fill='url(#box)' opacity='0.5'", "XX", "fill='url(#user)'",
       "opacity='0.5'"},
  };
  for (const Case& testCase : kCases) {
    SCOPED_TRACE(testCase.label);
    ExpectSceneMatches(HorizontalGradients(30) + "<text x='10' y='40' " +
                           std::string(testCase.textPaint) + " " + std::string(kDecorated) +
                           ";text-decoration-line:underline'>" + std::string(testCase.content) +
                           "</text>",
                       HorizontalGradients(30) + "<g " + std::string(testCase.referenceGroup) +
                           ">" + Band(10, kUnderlineTop, 20, testCase.referencePaint) +
                           Glyphs(10, 2, testCase.referencePaint) + "</g>",
                       testCase.label);
  }
}

TEST(TextDecorationPaintServer, GradientWithFallbackColorPaintsTheGradient) {
  // A fallback color paints only where its gradient cannot, so a drawable gradient paints the
  // lines as it paints the glyphs.
  struct Case {
    std::string_view label;
    std::string_view textPaint;
    std::string_view referencePaint;
  };
  constexpr Case kCases[] = {
      {"fill", "fill='url(#box) #20a040'", "fill='url(#user)'"},
      {"stroke", "fill='none' stroke='url(#box) #20a040' stroke-width='2'",
       "fill='none' stroke='url(#user)' stroke-width='2'"},
  };
  for (const Case& testCase : kCases) {
    SCOPED_TRACE(testCase.label);
    ExpectSceneMatches(
        HorizontalGradients(30) + "<text x='10' y='40' " + std::string(testCase.textPaint) + " " +
            std::string(kDecorated) + ";text-decoration-line:underline'>XX</text>",
        HorizontalGradients(30) + Band(10, kUnderlineTop, 20, testCase.referencePaint) +
            Glyphs(10, 2, testCase.referencePaint),
        testCase.label);
  }
}

TEST(TextDecorationPaintServer, DeclaringElementPaintsTheLineOverATransparentSpan) {
  // The text element declares the underline, so the line keeps the element's gradient where the
  // span's transparent fill paints no glyphs.
  ExpectSceneMatches(HorizontalGradients(30) + "<text x='10' y='40' fill='url(#box)' " +
                         std::string(kDecorated) +
                         ";text-decoration-line:underline'><tspan fill='transparent'>XX</tspan>"
                         "</text>",
                     HorizontalGradients(30) + Band(10, kUnderlineTop, 20, "fill='url(#user)'"),
                     "transparent_span");
}

TEST(TextDecorationPaintServer, TextPathAndTransformedTextMapOntoTheTextBox) {
  constexpr std::string_view kPaint = "fill='url(#user)'";
  // A straight path along the baseline places the glyphs where plain text places them.
  ExpectSceneMatches(
      HorizontalGradients(30) +
          "<path id='baseline' d='M 10 40 H 90' fill='none'/><text fill='url(#box)' " +
          std::string(kDecorated) +
          ";text-decoration-line:underline'><textPath href='#baseline'>XX</textPath>"
          "</text>",
      HorizontalGradients(30) + Band(10, kUnderlineTop, 20, kPaint) + Glyphs(10, 2, kPaint),
      "text_path");
  ExpectSceneMatches(HorizontalGradients(30) +
                         "<text x='10' y='40' transform='scale(2) translate(-5 -15)' "
                         "fill='url(#box)' " +
                         std::string(kDecorated) + ";text-decoration-line:underline'>XX</text>",
                     HorizontalGradients(30) + "<g transform='scale(2) translate(-5 -15)'>" +
                         Band(10, kUnderlineTop, 20, kPaint) + Glyphs(10, 2, kPaint) + "</g>",
                     "scaled");
}

// SVG 2, section 8.10, gives a glyph cell of vertical text a "width equal to the EM box" and a
// height equal to the horizontal advance when it is typeset sideways, or else to the vertical
// advance. CSS Writing Modes 4, section 4.2: "In vertical typographic mode, the central baseline is
// used as the dominant baseline when text-orientation is mixed or upright", and it is "halfway
// between the ascender (over) and descender (under) edges of the em box". Two 10px advances from
// (50, 10) with a 20px em box therefore make a text box of 20x20 at (40, 10).
TEST(TextDecorationPaintServer, VerticalTextMapsOntoItsGlyphCells) {
  struct Case {
    std::string_view label;
    std::string gradients;
  };
  const Case kCases[] = {
      {"across", Gradients("", "x1='40' x2='60' y1='0' y2='0'")},
      {"along", Gradients("x2='0' y2='1'", "x1='0' x2='0' y1='10' y2='30'")},
  };
  for (const Case& testCase : kCases) {
    for (const std::string_view orientation : {"mixed", "upright"}) {
      const std::string label = std::string(testCase.label) + "_" + std::string(orientation);
      SCOPED_TRACE(label);
      const auto scene = [&](std::string_view fill) {
        return testCase.gradients + "<text x='50' y='10' writing-mode='vertical-rl' fill='" +
               std::string(fill) + "' " + std::string(kDecorated) +
               ";text-decoration-line:underline;text-orientation:" + std::string(orientation) +
               "'>XX</text>";
      };
      ExpectSceneMatches(scene("url(#box)"), scene("url(#user)"), label);
    }
  }
}

/// Fills and strokes of vertical text map onto the box of all its glyph cells too, with or without
/// decorations. Two 10px advances and a 20px em box make a box of 20x20. It is centered on x=50
/// where the text stands on the central baseline. The `sideways-*` modes use the alphabetic
/// baseline, so the 16px ascent is on the side that the tops of the glyphs turn to and the 4px
/// descent is on the other side.
TEST(TextDecorationPaintServer, VerticalFillAndStrokeMapOntoTheGlyphCells) {
  struct Layout {
    std::string_view style;
    int left;
    int top = 40;
    std::string_view content = "XX";
  };
  constexpr Layout kLayouts[] = {
      {"writing-mode:vertical-rl;text-orientation:mixed", 40},
      {"writing-mode:vertical-rl;text-orientation:mixed", 40, 40, "X&#x4e00;"},
      {"writing-mode:vertical-lr;text-orientation:upright", 40},
      {"writing-mode:vertical-rl;text-orientation:sideways;dominant-baseline:central", 40},
      {"writing-mode:sideways-rl", 46},
      // Lines of `sideways-lr` text go up from the text position.
      {"writing-mode:sideways-lr", 34, 20},
  };
  for (const Layout& layout : kLayouts) {
    const auto range = [](int start) { return "='" + std::to_string(start) + "' "; };
    const std::string across =
        Gradients("", "y1='0' y2='0' x1" + range(layout.left) + "x2" + range(layout.left + 20));
    const std::string along = Gradients(
        "x2='0' y2='1'", "x1='0' x2='0' y1" + range(layout.top) + "y2" + range(layout.top + 20));
    for (const auto& [axis, gradients] : {std::pair("across", across), std::pair("along", along)}) {
      for (const std::string_view paint : {"fill", "stroke"}) {
        const std::string label = std::string(layout.style) + " " + std::string(layout.content) +
                                  " " + std::string(paint) + " " + axis;
        SCOPED_TRACE(label);
        const auto scene = [&](std::string_view server) {
          const std::string url = "url(#" + std::string(server) + ")";
          return gradients + "<text x='50' y='40' font-size='20' style='" +
                 std::string(layout.style) + "' " +
                 (paint == "fill" ? "fill='" + url + "'"
                                  : "fill='none' stroke-width='2' stroke='" + url + "'") +
                 ">" + std::string(layout.content) + "</text>";
        };
        ExpectSceneMatches(scene("box"), scene("user"), "vertical_glyph_cells");
      }
    }
  }
}

/// A pair of distinct user-space patterns `#patA` (red/yellow) and `#patB` (blue/cyan) with
/// non-uniform tiles so tile alignment and pattern selection are both pixel-observable.
constexpr std::string_view kPatterns =
    "<defs>"
    "<pattern id='patA' width='8' height='8' patternUnits='userSpaceOnUse'>"
    "<rect width='8' height='8' fill='#d02020'/>"
    "<rect width='4' height='4' fill='#ffe040'/>"
    "</pattern>"
    "<pattern id='patB' width='8' height='8' patternUnits='userSpaceOnUse'>"
    "<rect width='8' height='8' fill='#2040d0'/>"
    "<rect x='4' y='4' width='4' height='4' fill='#40e0ff'/>"
    "</pattern>"
    "</defs>";

/// An objectBoundingBox pattern `#boxPat` for a 20x20 text box at (10, 24) and the equivalent
/// userSpaceOnUse pattern `#userPat`.
constexpr std::string_view kObjectBoundingBoxPatterns =
    "<defs>"
    "<pattern id='boxPat' width='0.5' height='0.5' patternUnits='objectBoundingBox'>"
    "<rect width='10' height='10' fill='#d02020'/>"
    "<rect width='5' height='5' fill='#ffe040'/>"
    "</pattern>"
    "<pattern id='userPat' x='10' y='24' width='10' height='10' patternUnits='userSpaceOnUse'>"
    "<rect width='10' height='10' fill='#d02020'/>"
    "<rect width='5' height='5' fill='#ffe040'/>"
    "</pattern>"
    "</defs>";

TEST(TextDecorationPaintServer, PatternFillAndStrokePaintEachLine) {
  struct Line {
    std::string_view name;
    int top;
    bool beneathText;
  };
  constexpr Line kLines[] = {
      {"underline", kUnderlineTop, true},
      {"overline", kOverlineTop, true},
      {"line-through", kLineThroughTop, false},
  };
  for (const Line& line : kLines) {
    SCOPED_TRACE(line.name);
    {
      constexpr std::string_view kFill = "fill='url(#patA)'";
      const std::string band = Band(10, line.top, 20, kFill);
      const std::string glyphs = Glyphs(10, 2, kFill);
      ExpectSceneMatches(
          std::string(kPatterns) + "<text x='10' y='40' " + std::string(kFill) + " " +
              std::string(kDecorated) + ";text-decoration-line:" + std::string(line.name) +
              "'>XX</text>",
          std::string(kPatterns) + (line.beneathText ? band + glyphs : glyphs + band),
          "pattern_fill_" + std::string(line.name));
    }
    {
      constexpr std::string_view kStroke = "fill='none' stroke='url(#patB)' stroke-width='2'";
      const std::string band = Band(10, line.top, 20, kStroke);
      const std::string glyphs = Glyphs(10, 2, kStroke);
      ExpectSceneMatches(
          std::string(kPatterns) + "<text x='10' y='40' " + std::string(kStroke) + " " +
              std::string(kDecorated) + ";text-decoration-line:" + std::string(line.name) +
              "'>XX</text>",
          std::string(kPatterns) + (line.beneathText ? band + glyphs : glyphs + band),
          "pattern_stroke_" + std::string(line.name));
    }
  }
}

TEST(TextDecorationPaintServer, ObjectBoundingBoxPatternFillAndStrokeMapOntoTheTextBox) {
  constexpr std::string_view kTextFill = "fill='url(#boxPat)'";
  constexpr std::string_view kRefFill = "fill='url(#userPat)'";
  ExpectSceneMatches(std::string(kObjectBoundingBoxPatterns) + "<text x='10' y='40' " +
                         std::string(kTextFill) + " " + std::string(kDecorated) +
                         ";text-decoration-line:underline'>XX</text>",
                     std::string(kObjectBoundingBoxPatterns) +
                         Band(10, kUnderlineTop, 20, kRefFill) + Glyphs(10, 2, kRefFill),
                     "obb_pattern_fill");

  constexpr std::string_view kTextStroke = "fill='none' stroke='url(#boxPat)' stroke-width='2'";
  constexpr std::string_view kRefStroke = "fill='none' stroke='url(#userPat)' stroke-width='2'";
  ExpectSceneMatches(std::string(kObjectBoundingBoxPatterns) + "<text x='10' y='40' " +
                         std::string(kTextStroke) + " " + std::string(kDecorated) +
                         ";text-decoration-line:underline'>XX</text>",
                     std::string(kObjectBoundingBoxPatterns) +
                         Band(10, kUnderlineTop, 20, kRefStroke) + Glyphs(10, 2, kRefStroke),
                     "obb_pattern_stroke");
}

TEST(TextDecorationPaintServer, SpanOwnPatternFillPaintsInsideSolidAndPatternText) {
  struct Case {
    std::string_view label;
    std::string_view textPaint;
    std::string_view spanPaint;
    std::string_view line;
    int top;
    bool beneathText;
  };
  constexpr Case kCases[] = {
      {"span_pattern_in_solid_text_underline", "fill='#101010'", "fill='url(#patB)'", "underline",
       kUnderlineTop, true},
      {"span_pattern_in_solid_text_overline", "fill='#101010'", "fill='url(#patB)'", "overline",
       kOverlineTop, true},
      {"span_pattern_in_solid_text_line_through", "fill='#101010'", "fill='url(#patB)'",
       "line-through", kLineThroughTop, false},
      {"span_pattern_in_pattern_text_underline", "fill='url(#patA)'", "fill='url(#patB)'",
       "underline", kUnderlineTop, true},
      {"span_pattern_with_fallback_in_solid_text", "fill='#101010'", "fill='url(#patB) #20a040'",
       "underline", kUnderlineTop, true},
      {"span_pattern_with_fallback_in_pattern_text", "fill='url(#patA)'",
       "fill='url(#patB) #20a040'", "underline", kUnderlineTop, true},
  };
  for (const Case& testCase : kCases) {
    SCOPED_TRACE(testCase.label);
    const std::string band = Band(30, testCase.top, 20, "fill='url(#patB)'");
    const std::string spanGlyphs = Glyphs(30, 2, "fill='url(#patB)'");
    ExpectSceneMatches(std::string(kPatterns) + "<text x='10' y='40' font-size='20' " +
                           std::string(testCase.textPaint) + ">XX<tspan " +
                           std::string(testCase.spanPaint) +
                           " style='text-decoration-line:" + std::string(testCase.line) +
                           ";text-decoration-thickness:8px'>XX</tspan></text>",
                       std::string(kPatterns) + Glyphs(10, 2, testCase.textPaint) +
                           (testCase.beneathText ? band + spanGlyphs : spanGlyphs + band),
                       testCase.label);
  }
}

TEST(TextDecorationPaintServer, SpanOwnPatternStrokePaintsInsideSolidAndPatternText) {
  struct Case {
    std::string_view label;
    std::string_view textPaint;
    std::string_view spanPaint;
  };
  constexpr Case kCases[] = {
      {"span_pattern_stroke_in_solid_text", "fill='none' stroke='#101010' stroke-width='2'",
       "stroke='url(#patB)'"},
      {"span_pattern_stroke_in_pattern_text", "fill='none' stroke='url(#patA)' stroke-width='2'",
       "stroke='url(#patB)'"},
      {"span_pattern_stroke_with_fallback_in_solid_text",
       "fill='none' stroke='#101010' stroke-width='2'", "stroke='url(#patB) #20a040'"},
      {"span_pattern_stroke_with_fallback_in_pattern_text",
       "fill='none' stroke='url(#patA)' stroke-width='2'", "stroke='url(#patB) #20a040'"},
  };
  constexpr std::string_view kSpanRefPaint = "fill='none' stroke='url(#patB)' stroke-width='2'";
  for (const Case& testCase : kCases) {
    SCOPED_TRACE(testCase.label);
    ExpectSceneMatches(
        std::string(kPatterns) + "<text x='10' y='40' font-size='20' " +
            std::string(testCase.textPaint) + ">XX<tspan " + std::string(testCase.spanPaint) +
            " style='text-decoration:underline;"
            "text-decoration-thickness:8px'>XX</tspan></text>",
        std::string(kPatterns) + Glyphs(10, 2, testCase.textPaint) +
            Band(30, kUnderlineTop, 20, kSpanRefPaint) + Glyphs(30, 2, kSpanRefPaint),
        testCase.label);
  }
}

TEST(TextDecorationPaintServer, PatternWithFallbackColorPaintsThePattern) {
  struct Case {
    std::string_view label;
    std::string_view textPaint;
    std::string_view referencePaint;
  };
  constexpr Case kCases[] = {
      {"fill", "fill='url(#patA) #20a040'", "fill='url(#patA)'"},
      {"stroke", "fill='none' stroke='url(#patB) #20a040' stroke-width='2'",
       "fill='none' stroke='url(#patB)' stroke-width='2'"},
  };
  for (const Case& testCase : kCases) {
    SCOPED_TRACE(testCase.label);
    ExpectSceneMatches(
        std::string(kPatterns) + "<text x='10' y='40' " + std::string(testCase.textPaint) + " " +
            std::string(kDecorated) + ";text-decoration-line:underline'>XX</text>",
        std::string(kPatterns) + Band(10, kUnderlineTop, 20, testCase.referencePaint) +
            Glyphs(10, 2, testCase.referencePaint),
        "pattern_with_fallback_" + std::string(testCase.label));
  }
}

TEST(TextDecorationPaintServer, UnresolvedPaintServerUsesFallbackColor) {
  constexpr std::string_view kDegenerateDefs =
      "<defs>"
      "<pattern id='emptyPat' width='0' height='0'/>"
      "<linearGradient id='emptyGrad'/>"
      "</defs>";
  struct Case {
    std::string_view label;
    std::string_view paintAttr;
    std::string_view expectedPaint;
  };
  constexpr Case kCases[] = {
      {"missing_fill", "fill='url(#missing) #20a040'", "fill='#20a040'"},
      {"missing_stroke", "fill='none' stroke='url(#missing) #20a040' stroke-width='2'",
       "fill='none' stroke='#20a040' stroke-width='2'"},
      {"empty_pattern_fill", "fill='url(#emptyPat) #20a040'", "fill='#20a040'"},
      {"empty_pattern_stroke", "fill='none' stroke='url(#emptyPat) #20a040' stroke-width='2'",
       "fill='none' stroke='#20a040' stroke-width='2'"},
      {"empty_gradient_fill", "fill='url(#emptyGrad) #20a040'", "fill='#20a040'"},
      {"empty_gradient_stroke", "fill='none' stroke='url(#emptyGrad) #20a040' stroke-width='2'",
       "fill='none' stroke='#20a040' stroke-width='2'"},
  };
  for (const Case& testCase : kCases) {
    SCOPED_TRACE(testCase.label);
    ExpectSceneMatches(
        std::string(kDegenerateDefs) + "<text x='10' y='40' " + std::string(testCase.paintAttr) +
            " " + std::string(kDecorated) + ";text-decoration-line:underline'>XX</text>",
        Band(10, kUnderlineTop, 20, testCase.expectedPaint) + Glyphs(10, 2, testCase.expectedPaint),
        "text_" + std::string(testCase.label));
    ExpectSceneMatches(std::string(kDegenerateDefs) +
                           "<text x='10' y='40' font-size='20' fill='#101010'>XX<tspan " +
                           std::string(testCase.paintAttr) +
                           " style='text-decoration:underline;"
                           "text-decoration-thickness:8px'>XX</tspan></text>",
                       Glyphs(10, 2, "fill='#101010'") +
                           Band(30, kUnderlineTop, 20, testCase.expectedPaint) +
                           Glyphs(30, 2, testCase.expectedPaint),
                       "tspan_" + std::string(testCase.label));
  }
}

TEST(TextDecorationPaintServer, ContextPaintThroughUsePaintsDecorationAndGlyphs) {
  // A `<use>` with an objectBoundingBox gradient fill or stroke instantiating `<text>` with
  // `fill="context-fill"` / `stroke="context-stroke"` must compute non-empty context bounds from
  // the `<text>` subtree so the decoration's gradient maps across the text box.
  ExpectSceneMatches(
      HorizontalGradients(30) + "<defs><text id='t' x='10' y='40' fill='context-fill' " +
          std::string(kDecorated) +
          ";text-decoration-line:underline'><tspan fill='black'>XX</tspan></text></defs>"
          "<use href='#t' fill='url(#box)'/>",
      HorizontalGradients(30) + Band(10, kUnderlineTop, 20, "fill='url(#user)'") +
          Glyphs(10, 2, "fill='black'"),
      "use_context_fill_gradient_underline");

  ExpectSceneMatches(
      HorizontalGradients(30) +
          "<defs><text id='t' x='10' y='40' fill='none' stroke='context-stroke' stroke-width='2' " +
          std::string(kDecorated) +
          ";text-decoration-line:underline'><tspan fill='black' stroke='none'>XX</tspan>"
          "</text></defs><use href='#t' stroke='url(#box)'/>",
      HorizontalGradients(30) +
          Band(10, kUnderlineTop, 20, "fill='none' stroke='url(#user)' stroke-width='2'") +
          Glyphs(10, 2, "fill='black'"),
      "use_context_stroke_gradient_underline");

  ExpectSceneMatches(
      HorizontalGradients(30) + "<defs><text id='t' x='10' y='40' fill='context-fill' " +
          std::string(kDecorated) +
          ";text-decoration-line:underline'><tspan fill='black'>XX</tspan></text></defs>"
          "<use x='10' y='4' href='#t' fill='url(#box)'/>",
      HorizontalGradients(30) + "<g transform='translate(10 4)'>" +
          Band(10, kUnderlineTop, 20, "fill='url(#user)'") + Glyphs(10, 2, "fill='black'") + "</g>",
      "use_translated_context_fill_gradient_underline");

  ExpectSceneMatches(
      std::string(kObjectBoundingBoxPatterns) +
          "<defs><text id='t' x='10' y='40' fill='context-fill' " + std::string(kDecorated) +
          ";text-decoration-line:underline'><tspan fill='black'>XX</tspan></text></defs>"
          "<use href='#t' fill='url(#boxPat)'/>",
      std::string(kObjectBoundingBoxPatterns) +
          Band(10, kUnderlineTop, 20, "fill='url(#userPat)'") + Glyphs(10, 2, "fill='black'"),
      "use_context_fill_obb_pattern_underline");
}

/// A clip path, a mask and a filter that change nothing in a 100x100 document.
constexpr std::string_view kEffectsWithoutAnEffect =
    "<defs>"
    "<clipPath id='clip'><rect width='100' height='100'/></clipPath>"
    "<mask id='mask' maskUnits='userSpaceOnUse' x='0' y='0' width='100' height='100'>"
    "<rect width='100' height='100' fill='white'/></mask>"
    "<filter id='filter' filterUnits='userSpaceOnUse' x='0' y='0' width='100' height='100' "
    "color-interpolation-filters='sRGB'><feOffset/></filter>"
    "</defs>";

/// The attributes that give a span each effect of \ref kEffectsWithoutAnEffect that the active
/// renderer supports.
std::vector<std::string_view> SpanEffects() {
  std::vector<std::string_view> effects = {"clip-path='url(#clip)'", "mask='url(#mask)'"};
  if (ActiveRendererSupportsFeature(RendererBackendFeature::FilterEffects)) {
    effects.push_back("filter='url(#filter)'");
  }
  return effects;
}

TEST(TextDecorationPaintServer, PatternPaintsTheLineOfASpanWithAnEffect) {
  // `@` stands for the effect of the span that draws the glyphs. Its own paint is never the paint
  // of the line, so the line needs a tile of its own.
  struct Case {
    std::string_view label;
    std::string_view content;
    std::string_view linePaint;
    std::string_view glyphPaint = "fill='#101010'";
  };
  constexpr Case kCases[] = {
      {"fill",
       "<text x='10' y='40' fill='url(#patA)' font-size='20' style='text-decoration:underline;"
       "text-decoration-thickness:8px'><tspan @ fill='#101010'>XX</tspan></text>",
       "fill='url(#patA)'"},
      {"stroke",
       "<text x='10' y='40' fill='none' stroke='url(#patB)' stroke-width='2' font-size='20' "
       "style='text-decoration:underline;text-decoration-thickness:8px'>"
       "<tspan @ fill='#101010' stroke='none'>XX</tspan></text>",
       "fill='none' stroke='url(#patB)' stroke-width='2'"},
      {"fill_and_stroke",
       "<text x='10' y='40' fill='url(#patA)' stroke='url(#patB)' stroke-width='2' font-size='20' "
       "style='text-decoration:underline;text-decoration-thickness:8px'>"
       "<tspan @ fill='#101010' stroke='none'>XX</tspan></text>",
       "fill='url(#patA)' stroke='url(#patB)' stroke-width='2'"},
      {"span_with_another_pattern",
       "<text x='10' y='40' fill='url(#patA)' font-size='20' style='text-decoration:underline;"
       "text-decoration-thickness:8px'><tspan @ fill='url(#patB)'>XX</tspan></text>",
       "fill='url(#patA)'", "fill='url(#patB)'"},
      {"line_of_a_span_in_between",
       "<text x='10' y='40' fill='#2040d0' font-size='20'><tspan fill='url(#patA)' "
       "style='text-decoration:underline;text-decoration-thickness:8px'>"
       "<tspan @ fill='#101010'>XX</tspan></tspan></text>",
       "fill='url(#patA)'"},
      {"line_of_a_span_that_inherits_the_pattern",
       "<text x='10' y='40' fill='url(#patA)' font-size='20'><tspan "
       "style='text-decoration:underline;text-decoration-thickness:8px'>"
       "<tspan @ fill='#101010'>XX</tspan></tspan></text>",
       "fill='url(#patA)'"},
      {"line_of_a_group",
       "<g fill='#2040d0' style='text-decoration:underline;text-decoration-thickness:8px'>"
       "<text x='10' y='40' fill='url(#patA)' font-size='20'>"
       "<tspan @ fill='#101010'>XX</tspan></text></g>",
       "fill='url(#patA)'"},
      {"hidden_text",
       "<text x='10' y='40' fill='url(#patA)' visibility='hidden' font-size='20' "
       "style='text-decoration:underline;text-decoration-thickness:8px'>"
       "<tspan @ visibility='visible' fill='#101010'>XX</tspan></text>",
       "fill='url(#patA)'"},
      {"hidden_text_that_inherits_the_pattern",
       "<g fill='url(#patA)'><text x='10' y='40' visibility='hidden' font-size='20' "
       "style='text-decoration:underline;text-decoration-thickness:8px'>"
       "<tspan @ visibility='visible' fill='#101010'>XX</tspan></text></g>",
       "fill='url(#patA)'"},
  };
  for (const std::string_view effect : SpanEffects()) {
    SCOPED_TRACE(effect);
    for (const Case& testCase : kCases) {
      SCOPED_TRACE(testCase.label);
      std::string content(testCase.content);
      content.replace(content.find('@'), 1, effect);
      const std::string definitions = std::string(kPatterns) + std::string(kEffectsWithoutAnEffect);
      ExpectSceneMatches(definitions + content,
                         definitions + Band(10, kUnderlineTop, 20, testCase.linePaint) +
                             Glyphs(10, 2, testCase.glyphPaint),
                         "effect_span_" + std::string(testCase.label));
    }
  }
}

/// A text with a pattern underline, inside it \p overlines nested spans with a solid overline, and
/// in the last of them a span with a clip path.
std::string TextWithNestedLines(int overlines) {
  std::string svg = std::string(kPatterns) + std::string(kEffectsWithoutAnEffect) +
                    "<text x='10' y='40' fill='url(#patA)' " + std::string(kDecorated) +
                    ";text-decoration-line:underline'>";
  for (int i = 0; i < overlines; ++i) {
    svg += "<tspan fill='#101010' style='text-decoration:overline;text-decoration-thickness:8px'>";
  }
  svg += "<tspan clip-path='url(#clip)'>XX</tspan>";
  for (int i = 0; i < overlines; ++i) {
    svg += "</tspan>";
  }
  return svg + "</text>";
}

TEST(TextDecorationPaintServer, PatternPaintsTheLineOfASpanWithAnEffectUpToTheLineLimit) {
  // A span shows the lines of at most 64 elements. With more, it shows none.
  constexpr std::string_view kSolid = "fill='#101010'";
  const std::string glyphs = Glyphs(10, 2, kSolid);
  ExpectSceneMatches(TextWithNestedLines(63),
                     std::string(kPatterns) + Band(10, kUnderlineTop, 20, "fill='url(#patA)'") +
                         Band(10, kOverlineTop, 20, kSolid) + glyphs,
                     "64_elements_with_lines");
  ExpectSceneMatches(TextWithNestedLines(64), glyphs, "65_elements_with_lines");
}

TEST(TextDecorationPaintServer, ObjectBoundingBoxPatternAroundASpanWithAnEffectHasTheTextBox) {
  // The text box is 40x20 at (10, 24), and the span with the effect covers its right half. Both
  // patterns with objectBoundingBox units have the 10x10 tile of `#user` in the text box, and a
  // tile of half the width in the box of the span.
  const std::string definitions =
      std::string(kEffectsWithoutAnEffect) +
      "<defs>"
      "<pattern id='tile' width='0.25' height='0.5'>"
      "<rect width='10' height='10' fill='#d02020'/><rect width='5' height='5' fill='#ffe040'/>"
      "</pattern>"
      "<pattern id='content' x='10' y='24' width='10' height='10' patternUnits='userSpaceOnUse' "
      "patternContentUnits='objectBoundingBox'>"
      "<rect width='0.25' height='0.5' fill='#d02020'/>"
      "<rect width='0.125' height='0.25' fill='#ffe040'/>"
      "</pattern>"
      "<pattern id='user' x='10' y='24' width='10' height='10' patternUnits='userSpaceOnUse'>"
      "<rect width='10' height='10' fill='#d02020'/><rect width='5' height='5' fill='#ffe040'/>"
      "</pattern>"
      "</defs>";
  struct Case {
    std::string_view label;
    std::string_view textPaint;
    std::string_view linePaint;
  };
  constexpr Case kCases[] = {
      {"tile_fill", "fill='url(#tile)'", "fill='url(#user)'"},
      {"content_fill", "fill='url(#content)'", "fill='url(#user)'"},
      {"tile_stroke", "fill='none' stroke='url(#tile)' stroke-width='2'",
       "fill='none' stroke='url(#user)' stroke-width='2'"},
      {"content_stroke", "fill='none' stroke='url(#content)' stroke-width='2'",
       "fill='none' stroke='url(#user)' stroke-width='2'"},
  };
  constexpr std::string_view kSpanPaint = "fill='#101010' stroke='none'";
  for (const std::string_view effect : SpanEffects()) {
    SCOPED_TRACE(effect);
    for (const Case& testCase : kCases) {
      SCOPED_TRACE(testCase.label);
      ExpectSceneMatches(
          definitions + "<text x='10' y='40' " + std::string(testCase.textPaint) + " " +
              std::string(kDecorated) + ";text-decoration-line:underline'>XX<tspan " +
              std::string(effect) + " " + std::string(kSpanPaint) + ">XX</tspan></text>",
          definitions + Band(10, kUnderlineTop, 20, testCase.linePaint) +
              Glyphs(10, 2, testCase.linePaint) + Band(30, kUnderlineTop, 20, testCase.linePaint) +
              Glyphs(30, 2, kSpanPaint),
          "effect_span_box_" + std::string(testCase.label));
    }
  }
}

/// Patterns with objectBoundingBox units that have the 20x10 tile of `#user` in a 40x20 text box at
/// (10, 24), and a gradient. In the box of a part of the text, the tiles are smaller, and the
/// second glyph of that part has another color.
constexpr std::string_view kTextBoxPaintServers =
    "<defs>"
    "<pattern id='tile' width='0.5' height='0.5'>"
    "<rect width='20' height='10' fill='#d02020'/><rect width='10' height='5' fill='#ffe040'/>"
    "</pattern>"
    "<pattern id='content' x='10' y='24' width='20' height='10' patternUnits='userSpaceOnUse' "
    "patternContentUnits='objectBoundingBox'>"
    "<rect width='0.5' height='0.5' fill='#d02020'/>"
    "<rect width='0.25' height='0.25' fill='#ffe040'/>"
    "</pattern>"
    "<pattern id='view' width='0.5' height='0.5' patternContentUnits='objectBoundingBox' "
    "viewBox='0 0 4 2'>"
    "<rect width='4' height='2' fill='#d02020'/><rect width='2' height='1' fill='#ffe040'/>"
    "</pattern>"
    "<pattern id='user' x='10' y='24' width='20' height='10' patternUnits='userSpaceOnUse'>"
    "<rect width='20' height='10' fill='#d02020'/><rect width='10' height='5' fill='#ffe040'/>"
    "</pattern>"
    "<linearGradient id='shade'><stop stop-color='#e02020'/>"
    "<stop offset='1' stop-color='#2040e0'/></linearGradient>"
    "</defs>";

/// \p scene with `#user` in place of each pattern of \ref kTextBoxPaintServers that refers to the
/// box.
std::string WithUserSpacePatterns(std::string scene) {
  for (const std::string_view id : {"#tile", "#content", "#view"}) {
    for (std::size_t at = scene.find(id); at != std::string::npos; at = scene.find(id)) {
      scene.replace(at, id.size(), "#user");
    }
  }
  return scene;
}

/// \p content with \p effect in place of `@`.
std::string WithEffect(std::string_view content, std::string_view effect) {
  std::string scene(content);
  return scene.replace(scene.find('@'), 1, effect);
}

/// A text with `@` in place of the effect of a span, which changes nothing else in the picture.
struct TextWithASpanEffect {
  std::string_view label;
  std::string_view content;
};

constexpr TextWithASpanEffect kTextsWithASpanEffect[] = {
    {"glyph_fill",
     "<text x='10' y='40' font-size='20' fill='#101010'>XX<tspan @ fill='url(#tile)'>XX</tspan>"
     "</text>"},
    {"glyph_fill_that_the_span_inherits",
     "<text x='10' y='40' font-size='20' fill='url(#tile)'>XX<tspan @>XX</tspan></text>"},
    {"glyph_stroke",
     "<text x='10' y='40' font-size='20' fill='#101010'>XX<tspan @ stroke='url(#tile)' "
     "stroke-width='4'>XX</tspan></text>"},
    {"pattern_content_units",
     "<text x='10' y='40' font-size='20' fill='#101010'>XX<tspan @ fill='url(#content)' "
     "stroke='url(#content)' stroke-width='4'>XX</tspan></text>"},
    {"pattern_content_units_with_a_view_box",
     "<text x='10' y='40' font-size='20' fill='#101010'>XX<tspan @ fill='url(#view)' "
     "stroke='url(#view)' stroke-width='4'>XX</tspan></text>"},
    {"glyph_fill_of_a_span_inside",
     "<text x='10' y='40' font-size='20' fill='#101010'>XX<tspan @>X<tspan fill='url(#tile)'>X"
     "</tspan></tspan></text>"},
    {"glyph_stroke_of_a_span_inside",
     "<text x='10' y='40' font-size='20' fill='#101010'>XX<tspan @>X<tspan stroke='url(#tile)' "
     "stroke-width='4'>X</tspan></tspan></text>"},
    {"line_of_the_span",
     "<text x='10' y='40' font-size='20' fill='#101010'>XX<tspan @ fill='url(#tile)' "
     "style='text-decoration:overline;text-decoration-thickness:8px'>XX</tspan></text>"},
    {"line_of_the_span_with_a_stroke",
     "<text x='10' y='40' font-size='20' fill='#101010'>XX<tspan @ fill='none' "
     "stroke='url(#tile)' stroke-width='2' "
     "style='text-decoration:overline;text-decoration-thickness:8px'>XX</tspan></text>"},
    {"line_of_a_span_inside",
     "<text x='10' y='40' font-size='20' fill='#101010'>XX<tspan @>X<tspan fill='url(#tile)' "
     "style='text-decoration:overline;text-decoration-thickness:8px'>X</tspan></tspan></text>"},
    {"line_of_the_text",
     "<text x='10' y='40' font-size='20' fill='url(#tile)' "
     "style='text-decoration:overline;text-decoration-thickness:8px'>XX"
     "<tspan @ fill='url(#tile)'>XX</tspan></text>"},
    {"line_of_the_text_with_a_fill_and_a_stroke",
     "<text x='10' y='40' font-size='20' fill='url(#tile)' stroke='url(#content)' "
     "stroke-width='2' style='text-decoration:overline;text-decoration-thickness:8px'>XX"
     "<tspan @>XX</tspan></text>"},
    {"line_of_the_text_and_of_the_span",
     "<text x='10' y='40' font-size='20' fill='url(#tile)' "
     "style='text-decoration:overline;text-decoration-thickness:8px'>XX<tspan @ "
     "style='text-decoration:underline;text-decoration-thickness:8px'>XX</tspan></text>"},
    {"line_of_a_span_in_between",
     "<text x='10' y='40' font-size='20' fill='#101010'>XX<tspan fill='url(#tile)' "
     "style='text-decoration:overline;text-decoration-thickness:8px'>"
     "<tspan @ fill='url(#tile)'>XX</tspan></tspan></text>"},
    {"line_of_a_group",
     "<g fill='#2040d0' style='text-decoration:overline;text-decoration-thickness:8px'>"
     "<text x='10' y='40' font-size='20' fill='url(#tile)'>XX<tspan @>XX</tspan></text></g>"},
    {"first_line",
     "<style>text::first-line { fill: url(#tile) }</style>"
     "<text x='10' y='40' font-size='20' fill='#101010'>XX<tspan @>XX</tspan></text>"},
    {"first_line_stroke",
     "<style>text::first-line { stroke: url(#tile); stroke-width: 4px }</style>"
     "<text x='10' y='40' font-size='20' fill='#101010'>XX<tspan @>XX</tspan></text>"},
    {"first_letter",
     "<style>text::first-letter { fill: url(#tile) }</style>"
     "<text x='20' y='40' font-size='20' fill='#101010'><tspan @>X</tspan>"
     "<tspan x='10'>X</tspan><tspan x='30'>XX</tspan></text>"},
    {"user_space_pattern",
     "<text x='10' y='40' font-size='20' fill='url(#user)' "
     "style='text-decoration:overline;text-decoration-thickness:8px'>XX"
     "<tspan @ fill='url(#user)'>XX</tspan></text>"},
    {"gradient",
     "<text x='10' y='40' font-size='20' fill='url(#shade)' "
     "style='text-decoration:overline;text-decoration-thickness:8px'>XX"
     "<tspan @ fill='url(#shade)' stroke='url(#shade)' stroke-width='2'>XX</tspan></text>"},
    {"text_in_a_pattern",
     "<pattern id='outer' width='100' height='100' patternUnits='userSpaceOnUse'>"
     "<text x='10' y='40' font-size='20' fill='#101010'>XX<tspan @ fill='url(#tile)'>XX</tspan>"
     "</text></pattern><rect width='100' height='100' fill='url(#outer)'/>"},
};

class SpanEffectPaintServerTest : public testing::TestWithParam<TextWithASpanEffect> {};

TEST_P(SpanEffectPaintServerTest, SpanWithAnEffectHasThePaintServersOfTheTextBox) {
  // SVG 2, section 11.2: objectBoundingBox units are relative to the whole text, also for a span.
  const std::string definitions =
      std::string(kTextBoxPaintServers) + std::string(kEffectsWithoutAnEffect);
  std::vector<std::string_view> effects = SpanEffects();
  effects.push_back("");  // The same text is right without an effect.
  const std::string label = "effect_span_" + std::string(GetParam().label);
  const RendererBitmap expected = RenderDecorationScene(
      definitions + WithUserSpacePatterns(WithEffect(GetParam().content, "")));
  ExpectVisible(expected, label);
  for (const std::string_view effect : effects) {
    SCOPED_TRACE(testing::Message() << "effect: " << effect);
    editor::tests::CompareBitmapToBitmap(
        RenderDecorationScene(definitions + WithEffect(GetParam().content, effect)), expected,
        label, editor::tests::PixelmatchIdentityParams());
  }
}

INSTANTIATE_TEST_SUITE_P(Texts, SpanEffectPaintServerTest, testing::ValuesIn(kTextsWithASpanEffect),
                         [](const testing::TestParamInfo<TextWithASpanEffect>& info) {
                           return std::string(info.param.label);
                         });

TEST(TextDecorationPaintServer, SpanWithAnEffectFollowsTheTextBox) {
  // One renderer draws the document after each change of the text element. The last steps move the
  // text and change the size of its box, and so the place and the size of the tile.
  struct Step {
    std::string_view attribute;
    std::string_view value;
  };
  constexpr Step kSteps[] = {
      {"fill", "url(#tile)"},  {"fill", "#20a040"},    {"fill", "url(#content)"},
      {"fill", "url(#shade)"}, {"fill", "url(#tile)"}, {"x", "20"},
      {"dx", "0 10"},
  };
  const std::string definitions =
      std::string(kTextBoxPaintServers) + std::string(kEffectsWithoutAnEffect);
  const auto scene = [&](std::string_view effect) {
    return definitions +
           "<text id='text' x='10' y='40' font-size='20' style='text-decoration:"
           "overline;text-decoration-thickness:8px'>XX<tspan " +
           std::string(effect) + " fill='url(#tile)'>XX</tspan></text>";
  };
  SVGDocument document = tests::DecorationDocument(scene("clip-path='url(#clip)'"));
  const std::unique_ptr<RendererInterface> renderer = CreateActiveRendererInstance();
  for (std::size_t last = 0; last < std::size(kSteps); ++last) {
    SCOPED_TRACE(testing::Message() << "step " << last);
    document.querySelector("#text")->setAttribute(kSteps[last].attribute, kSteps[last].value);
    SVGDocument expectedDocument = tests::DecorationDocument(scene(""));
    for (std::size_t i = 0; i <= last; ++i) {
      expectedDocument.querySelector("#text")->setAttribute(kSteps[i].attribute, kSteps[i].value);
    }
    const std::unique_ptr<RendererInterface> expectedRenderer = CreateActiveRendererInstance();
    expectedRenderer->draw(expectedDocument);
    const RendererBitmap expected = SnapshotActiveFrame(*expectedRenderer);
    for (int frame = 0; frame < 2; ++frame) {
      SCOPED_TRACE(testing::Message() << "frame " << frame);
      renderer->draw(document);
      editor::tests::CompareBitmapToBitmap(SnapshotActiveFrame(*renderer), expected,
                                           "span_follows_the_text_box",
                                           editor::tests::PixelmatchIdentityParams());
    }
  }
}

}  // namespace
}  // namespace donner::svg
