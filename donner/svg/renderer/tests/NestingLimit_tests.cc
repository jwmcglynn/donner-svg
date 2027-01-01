/// @file
/// Tests of the number of masks, markers and patterns that can be inside each other.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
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

/// What a chain is made of. `Mixed` takes turns with patterns, masks and markers.
enum class Kind { Pattern, SpanPattern, Mask, Marker, Mixed };

/// The kind of the reference \p index of a chain of \p kind.
Kind KindAt(Kind kind, int index) {
  constexpr std::array<Kind, 3> kMixed = {Kind::Pattern, Kind::Mask, Kind::Marker};
  return kind == Kind::Mixed ? kMixed[static_cast<size_t>(index) % kMixed.size()] : kind;
}

/// An element that uses \p id. It looks like a white square if what it uses holds one.
std::string Use(Kind kind, const std::string& id) {
  const std::string url = "url(#" + id + ")";
  switch (KindAt(kind, 0)) {
    case Kind::SpanPattern: return SpanSquare(url);
    case Kind::Mask:
      return "<rect width=\"64\" height=\"64\" fill=\"white\" mask=\"" + url + "\"/>";
    case Kind::Marker: return "<path d=\"M0 0\" marker-start=\"" + url + "\"/>";
    default: return Square(url);
  }
}

/// A mask, marker or pattern that holds \p content. A tile is drawn with two pixels per unit, so a
/// pattern halves its units, or the tiles would get twice as large with each pattern.
std::string Define(Kind kind, const std::string& id, std::string_view content) {
  switch (kind) {
    case Kind::Mask:
      return "<mask id=\"" + id +
             "\" maskUnits=\"userSpaceOnUse\" x=\"0\" y=\"0\" width=\"64\" height=\"64\">" +
             std::string(content) + "</mask>";
    case Kind::Marker:
      return "<marker id=\"" + id +
             "\" markerUnits=\"userSpaceOnUse\" markerWidth=\"64\" markerHeight=\"64\">" +
             std::string(content) + "</marker>";
    default:
      return "<pattern id=\"" + id +
             "\" patternUnits=\"userSpaceOnUse\" width=\"64\" height=\"64\" "
             "patternTransform=\"scale(.5)\">" +
             std::string(content) + "</pattern>";
  }
}

/// \p length masks, markers or patterns, of which each one uses the next one and the last one holds
/// \p content. The IDs are \p name and a number from 0.
std::string Chain(Kind kind, std::string_view name, int length, std::string_view content) {
  const auto id = [&](int index) { return std::string(name) + std::to_string(index); };
  std::string result;
  for (int i = 0; i < length; ++i) {
    result += Define(KindAt(kind, i), id(i),
                     i + 1 == length ? std::string(content) : Use(KindAt(kind, i + 1), id(i + 1)));
  }
  return result;
}

/// A lime square with a mask that holds a white square and then \p maskContent. Without the white
/// square, a mask that lost \p maskContent would hide the lime square anyway.
std::string MaskedSquare(std::string_view maskContent) {
  return Define(Kind::Mask, "mask", Square("white") + std::string(maskContent)) +
         "<rect width=\"64\" height=\"64\" fill=\"lime\" mask=\"url(#mask)\"/>";
}

/// \p upper in the upper half of the document, and then \p lower in the lower half.
std::string Halves(std::string_view upper, std::string_view lower) {
  return "<svg width=\"32\" height=\"16\">" + std::string(upper) +
         "</svg><svg y=\"16\" width=\"32\" height=\"16\">" + std::string(lower) + "</svg>";
}

class NestingLimitTests : public testing::TestWithParam<Kind> {
protected:
  void SetUp() override {
    if (GetParam() == Kind::SpanPattern) {
      DONNER_SKIP_UNLESS_TEXT_BUILT_IN();
      ExpectSameDrawing(SpanSquare("lime"), Square("lime"), "span_covers_the_square");
    }
  }
};

TEST_P(NestingLimitTests, ContentPastTheLimitIsNotDrawn) {
  const auto chain = [](int length) {
    return Chain(GetParam(), "c", length, Square("white")) + Use(GetParam(), "c0");
  };
  ExpectSameDrawing(chain(64), Square("white"), "at_limit");
  ExpectSameDrawing(chain(65), "", "past_limit");
}

/// What the limit refuses could hide something, so the mask hides the lime square.
TEST_P(NestingLimitTests, MaskWithContentPastTheLimitShowsNothing) {
  const auto masked = [](int length) {
    return Chain(GetParam(), "c", length, Square("white")) + MaskedSquare(Use(GetParam(), "c0"));
  };
  ExpectSameDrawing(masked(63), Square("lime"), "in_mask_at_limit");
  ExpectSameDrawing(masked(64), "", "in_mask_past_limit");
}

/// The upper half instantiates the end of the chain. The lower half draws it again inside the rest
/// of the chain.
TEST_P(NestingLimitTests, LimitCountsWhereContentIsDrawn) {
  const auto halves = [](int length, bool inMask) {
    const std::string lower = Use(GetParam(), "c0");
    return Chain(GetParam(), "end", 40, Square("white")) +
           Chain(GetParam(), "c", length, Use(GetParam(), "end0")) +
           Halves(Use(GetParam(), "end0"), inMask ? MaskedSquare(lower) : lower);
  };
  const std::string onlyUpper = Halves(Square("white"), "");
  ExpectSameDrawing(halves(24, false), Square("white"), "drawn_at_limit");
  ExpectSameDrawing(halves(25, false), onlyUpper, "drawn_past_limit");
  ExpectSameDrawing(halves(23, true), Halves(Square("white"), Square("lime")),
                    "drawn_in_mask_at_limit");
  ExpectSameDrawing(halves(24, true), onlyUpper, "drawn_in_mask_past_limit");
}

INSTANTIATE_TEST_SUITE_P(Kinds, NestingLimitTests,
                         testing::Values(Kind::Pattern, Kind::SpanPattern, Kind::Mask, Kind::Marker,
                                         Kind::Mixed),
                         [](const testing::TestParamInfo<Kind>& info) {
                           constexpr std::array<const char*, 5> kNames = {
                               "Pattern", "SpanPattern", "Mask", "Marker", "Mixed"};
                           return std::string(kNames[static_cast<size_t>(info.param)]);
                         });

TEST(NestingLimitFallbackTests, PatternPastTheLimitUsesItsFallback) {
  ExpectSameDrawing(Define(Kind::Pattern, "end", Square("red")) +
                        Chain(Kind::Pattern, "c", 64, Square("url(#end) green")) +
                        Use(Kind::Pattern, "c0"),
                    Square("green"), "fallback");
}

}  // namespace
}  // namespace donner::svg
