/// @file
/// Tests of the number of masks, markers and patterns that can be inside each other.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <utility>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/Renderer.h"
#include "donner/svg/renderer/tests/RendererTestBackend.h"
#include "donner/svg/text/tests/TextTierTestUtils.h"

namespace donner::svg {
namespace {

/// Draws a 32x32 document that holds \p content.
RendererBitmap Draw(std::string_view content) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto parsed = parser::SVGParser::ParseSVG(
      "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"32\" height=\"32\">" +
          std::string(content) + "</svg>",
      warnings);
  EXPECT_THAT(parsed, NoParseError());
  SVGDocument document = std::move(parsed).result();
  Renderer renderer;
  renderer.draw(document);
  return renderer.takeSnapshot();
}

void ExpectSameDrawing(std::string_view content, std::string_view expectedContent,
                       std::string_view label) {
  SCOPED_TRACE(label);
  editor::tests::CompareBitmapToBitmap(Draw(content), Draw(expectedContent),
                                       "nesting_limit_" + std::string(label),
                                       editor::tests::PixelmatchIdentityParams());
}

/// A square that covers the document and the tile of a pattern.
std::string Square(std::string_view paint) {
  return "<rect width=\"64\" height=\"64\" fill=\"" + std::string(paint) + "\"/>";
}

/// A letter in a text span. Its stem is so wide that it covers what \ref Square covers.
std::string SpanSquare(std::string_view paint) {
  return "<text x=\"32\" y=\"600\" font-size=\"2000\" text-anchor=\"middle\"><tspan fill=\"" +
         std::string(paint) + "\">I</tspan></text>";
}

using MakeSquare = std::string (*)(std::string_view paint);

/// A chain of \p length patterns, of which each one paints \p square with the next one and the last
/// one with \p paint. The IDs are \p name and a number from 0. A tile is drawn with two pixels per
/// unit, so each pattern halves its units, or the tiles would get twice as large with each pattern.
std::string PatternChain(MakeSquare square, std::string_view name, int length,
                         std::string_view paint) {
  std::string result;
  for (int i = 0; i < length; ++i) {
    const std::string id = std::string(name) + std::to_string(i);
    const std::string next = i + 1 == length
                                 ? std::string(paint)
                                 : "url(#" + std::string(name) + std::to_string(i + 1) + ")";
    result += "<pattern id=\"" + id +
              "\" patternUnits=\"userSpaceOnUse\" width=\"64\" height=\"64\" "
              "patternTransform=\"scale(.5)\">" +
              square(next) + "</pattern>";
  }
  return result;
}

/// A lime square with a mask that holds a white square and then \p maskContent. Without the white
/// square, a mask that lost \p maskContent would hide the lime square anyway.
std::string MaskedSquare(std::string_view maskContent) {
  return "<mask id=\"mask\" maskUnits=\"userSpaceOnUse\" x=\"0\" y=\"0\" width=\"32\" "
         "height=\"32\">" +
         Square("white") + std::string(maskContent) +
         "</mask><rect width=\"64\" height=\"64\" fill=\"lime\" mask=\"url(#mask)\"/>";
}

TEST(NestingLimitTests, MaskShowsNothingWithAPatternPastTheLimit) {
  const auto masked = [](int length) {
    return PatternChain(&Square, "p", length, "white") + MaskedSquare(Square("url(#p0)"));
  };
  ExpectSameDrawing(masked(63), Square("lime"), "patterns_at_limit");
  ExpectSameDrawing(masked(64), "", "patterns_past_limit");
}

TEST(NestingLimitTests, MaskShowsNothingWithAMarkerPastTheLimit) {
  const auto masked = [](int length) {
    std::string markers;
    for (int i = 0; i < length; ++i) {
      markers += "<marker id=\"k" + std::to_string(i) +
                 "\" markerUnits=\"userSpaceOnUse\" markerWidth=\"32\" markerHeight=\"32\">" +
                 (i + 1 == length ? Square("white")
                                  : "<path d=\"M0 0\" marker-start=\"url(#k" +
                                        std::to_string(i + 1) + ")\"/>") +
                 "</marker>";
    }
    return markers + MaskedSquare("<path d=\"M0 0\" marker-start=\"url(#k0)\"/>");
  };
  ExpectSameDrawing(masked(63), Square("lime"), "markers_at_limit");
  ExpectSameDrawing(masked(64), "", "markers_past_limit");
}

/// The last mask shows or hides what is in the mask before it.
TEST(NestingLimitTests, MaskShowsNothingWithAMaskPastTheLimit) {
  const auto masked = [](int length, std::string_view last) {
    std::string masks;
    for (int i = 0; i < length; ++i) {
      const std::string content =
          i + 1 == length ? "fill=\"" + std::string(last) + "\""
                          : "fill=\"white\" mask=\"url(#m" + std::to_string(i + 1) + ")\"";
      masks += "<mask id=\"m" + std::to_string(i) +
               "\" maskUnits=\"userSpaceOnUse\" x=\"0\" y=\"0\" width=\"32\" height=\"32\">"
               "<rect width=\"32\" height=\"32\" " +
               content + "/></mask>";
    }
    return masks + "<rect width=\"32\" height=\"32\" fill=\"lime\" mask=\"url(#m0)\"/>";
  };
  ExpectSameDrawing(masked(64, "white"), Square("lime"), "masks_at_limit");
  ExpectSameDrawing(masked(65, "black"), "", "masks_past_limit");
}

TEST(NestingLimitTests, PatternPastTheLimitUsesItsFallback) {
  ExpectSameDrawing(PatternChain(&Square, "end", 1, "red") +
                        PatternChain(&Square, "p", 64, "url(#end0) green") + Square("url(#p0)"),
                    Square("green"), "fallback");
}

/// The first square instantiates the end of the chain, and the second one draws it again inside the
/// other patterns.
TEST(NestingLimitTests, CountsWhereAPatternIsDrawn) {
  const auto squares = [](int length) {
    return PatternChain(&Square, "end", 40, "green") +
           PatternChain(&Square, "p", length, "url(#end0)") +
           "<rect width=\"32\" height=\"16\" fill=\"url(#end0)\"/>"
           "<rect y=\"16\" width=\"32\" height=\"16\" fill=\"url(#p0)\"/>";
  };
  ExpectSameDrawing(squares(24), Square("green"), "drawn_at_limit");
  ExpectSameDrawing(squares(25), "<rect width=\"32\" height=\"16\" fill=\"green\"/>",
                    "drawn_past_limit");
}

TEST(NestingLimitTests, PatternsOfTextSpansCount) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  ExpectSameDrawing(SpanSquare("lime"), Square("lime"), "span_covers_the_square");

  const auto chain = [](int length) {
    return PatternChain(&SpanSquare, "p", length, "lime") + SpanSquare("url(#p0)");
  };
  ExpectSameDrawing(chain(64), Square("lime"), "spans_at_limit");
  ExpectSameDrawing(chain(65), "", "spans_past_limit");

  const auto masked = [](int length) {
    return PatternChain(&SpanSquare, "p", length, "white") + MaskedSquare(SpanSquare("url(#p0)"));
  };
  ExpectSameDrawing(masked(63), Square("lime"), "spans_at_limit_in_mask");
  ExpectSameDrawing(masked(64), "", "spans_past_limit_in_mask");
}

TEST(NestingLimitTests, CountsWhereAPatternOfATextSpanIsDrawn) {
  DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
  const auto squares = [](int length) {
    return PatternChain(&SpanSquare, "end", 40, "green") +
           PatternChain(&SpanSquare, "p", length, "url(#end0)") +
           "<svg width=\"32\" height=\"16\">" + SpanSquare("url(#end0)") +
           "</svg><svg y=\"16\" width=\"32\" height=\"16\">" + SpanSquare("url(#p0)") + "</svg>";
  };
  ExpectSameDrawing(squares(24), Square("green"), "spans_drawn_at_limit");
  ExpectSameDrawing(squares(25), "<rect width=\"32\" height=\"16\" fill=\"green\"/>",
                    "spans_drawn_past_limit");
}

}  // namespace
}  // namespace donner::svg
