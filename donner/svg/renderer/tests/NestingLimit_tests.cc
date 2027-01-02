/// @file
/// Tests of the number of masks, markers and patterns that can be inside each other.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/encoding/Base64.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/components/RenderingInstanceComponent.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/Renderer.h"
#include "donner/svg/renderer/tests/RendererTestBackend.h"
#include "donner/svg/tests/ParserTestUtils.h"
#include "donner/svg/text/tests/TextTierTestUtils.h"

namespace donner::svg {
namespace {

using editor::tests::CompareBitmapToBitmap;
using editor::tests::PixelmatchIdentityParams;
using testing::Eq;

/// Parses a 32x32 document that holds \p content.
SVGDocument Parse(std::string_view content) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto parsed = parser::SVGParser::ParseSVG(
      "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"32\" height=\"32\">" +
          std::string(content) + "</svg>",
      warnings);
  EXPECT_THAT(parsed, NoParseError());
  return std::move(parsed).result();
}

/// Draws a 32x32 document that holds \p content.
RendererBitmap Draw(std::string_view content) {
  SVGDocument document = Parse(content);
  Renderer renderer;
  renderer.draw(document);
  return renderer.takeSnapshot();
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

/// What a chain is made of. `Mixed` takes turns with patterns, masks and markers. In `Mask`, each
/// third reference is a pattern. In `MaskLayers`, each third one is one of two mask layers and the
/// others are patterns. With masks only, a chain would reach the limit of surfaces first.
enum class Kind { Pattern, SpanPattern, Mask, MaskLayers, Marker, Mixed };

/// The kind of the reference \p index of a chain of \p kind.
Kind KindAt(Kind kind, int index) {
  constexpr std::array<Kind, 3> kMixed = {Kind::Pattern, Kind::Mask, Kind::Marker};
  constexpr std::array<Kind, 3> kMasks = {Kind::Mask, Kind::Mask, Kind::Pattern};
  constexpr std::array<Kind, 3> kMaskLayers = {Kind::MaskLayers, Kind::Pattern, Kind::Pattern};
  const size_t turn = static_cast<size_t>(index) % 3;
  switch (kind) {
    case Kind::Mixed: return kMixed[turn];
    case Kind::Mask: return kMasks[turn];
    case Kind::MaskLayers: return kMaskLayers[turn];
    default: return kind;
  }
}

/// An element that uses the reference \p index of a chain of \p kind, whose ID is \p name and the
/// index. It looks like a white square if what it uses holds one.
std::string Use(Kind kind, std::string_view name, int index = 0) {
  const std::string url = "url(#" + std::string(name) + std::to_string(index) + ")";
  const std::string square = "<rect width=\"64\" height=\"64\" fill=\"white\" ";
  switch (KindAt(kind, index)) {
    case Kind::SpanPattern: return SpanSquare(url);
    case Kind::Mask: return square + "mask=\"" + url + "\"/>";
    case Kind::MaskLayers:
      return square + "style=\"mask: " + url +
             ", linear-gradient(white, white); mask-composite: intersect\"/>";
    case Kind::Marker: return "<path d=\"M0 0\" marker-start=\"" + url + "\"/>";
    default: return Square(url);
  }
}

/// A mask, marker or pattern that holds \p content. A tile is drawn with two pixels per unit, so a
/// pattern halves its units, or the tiles would get twice as large with each pattern.
std::string Define(Kind kind, const std::string& id, std::string_view content) {
  switch (kind) {
    case Kind::Mask:
    case Kind::MaskLayers:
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
  std::string result;
  for (int i = 0; i < length; ++i) {
    result += Define(KindAt(kind, i), std::string(name) + std::to_string(i),
                     i + 1 == length ? std::string(content) : Use(kind, name, i + 1));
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
      CompareBitmapToBitmap(Draw(SpanSquare("lime")), Draw(Square("lime")),
                            "span_covers_the_square", PixelmatchIdentityParams());
    }
  }
};

TEST_P(NestingLimitTests, ContentPastTheLimitIsNotDrawn) {
  const auto chain = [](int length) {
    return Chain(GetParam(), "c", length, Square("white")) + Use(GetParam(), "c");
  };
  CompareBitmapToBitmap(Draw(chain(64)), Draw(Square("white")), "at_limit",
                        PixelmatchIdentityParams());
  CompareBitmapToBitmap(Draw(chain(65)), Draw(""), "past_limit", PixelmatchIdentityParams());
}

/// What the limit refuses could hide something, so the mask hides the lime square.
TEST_P(NestingLimitTests, MaskWithContentPastTheLimitShowsNothing) {
  const auto masked = [](int length) {
    return Chain(GetParam(), "c", length, Square("white")) + MaskedSquare(Use(GetParam(), "c"));
  };
  CompareBitmapToBitmap(Draw(masked(63)), Draw(Square("lime")), "in_mask_at_limit",
                        PixelmatchIdentityParams());
  CompareBitmapToBitmap(Draw(masked(64)), Draw(""), "in_mask_past_limit",
                        PixelmatchIdentityParams());
}

/// The upper half instantiates the end of the chain. The lower half draws it again inside the rest
/// of the chain. The end is short because both halves together must stay below the 256 surfaces
/// that the CPU renderer can use in a frame. Each `MaskLayers` takes several of them.
TEST_P(NestingLimitTests, LimitCountsWhereContentIsDrawn) {
  const auto halves = [](int length, bool inMask) {
    const std::string lower = Use(GetParam(), "c");
    return Chain(GetParam(), "end", 10, Square("white")) +
           Chain(GetParam(), "c", length, Use(GetParam(), "end")) +
           Halves(Use(GetParam(), "end"), inMask ? MaskedSquare(lower) : lower);
  };
  const std::string onlyUpper = Halves(Square("white"), "");
  CompareBitmapToBitmap(Draw(halves(54, false)), Draw(Square("white")), "drawn_at_limit",
                        PixelmatchIdentityParams());
  CompareBitmapToBitmap(Draw(halves(55, false)), Draw(onlyUpper), "drawn_past_limit",
                        PixelmatchIdentityParams());
  CompareBitmapToBitmap(Draw(halves(53, true)), Draw(Halves(Square("white"), Square("lime"))),
                        "drawn_in_mask_at_limit", PixelmatchIdentityParams());
  CompareBitmapToBitmap(Draw(halves(54, true)), Draw(onlyUpper), "drawn_in_mask_past_limit",
                        PixelmatchIdentityParams());
}

std::string KindName(const testing::TestParamInfo<Kind>& info) {
  constexpr std::array<const char*, 6> kNames = {"Pattern",    "SpanPattern", "Mask",
                                                 "MaskLayers", "Marker",      "Mixed"};
  return kNames[static_cast<size_t>(info.param)];
}

INSTANTIATE_TEST_SUITE_P(Kinds, NestingLimitTests,
                         testing::Values(Kind::Pattern, Kind::SpanPattern, Kind::Mask,
                                         Kind::MaskLayers, Kind::Marker, Kind::Mixed),
                         KindName);

/// An `<image>` of a document with a chain of \p length patterns that only its filter image draws.
/// It looks like a white square.
std::string ImageWithFilterImage(int length) {
  std::string document = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"32\" height=\"32\">" +
                         Chain(Kind::Pattern, "f", length, Square("white")) +
                         "<defs><g id=\"source\">" + Use(Kind::Pattern, "f") +
                         "</g></defs><filter id=\"filter\" filterUnits=\"userSpaceOnUse\" x=\"0\" "
                         "y=\"0\" width=\"32\" height=\"32\"><feImage href=\"#source\"/></filter>"
                         "<rect width=\"32\" height=\"32\" filter=\"url(#filter)\"/></svg>";
  return "<image width=\"32\" height=\"32\" href=\"data:image/svg+xml;base64," +
         EncodeBase64Data(std::vector<uint8_t>(document.begin(), document.end())) + "\"/>";
}

/// The filter image of an embedded document is drawn inside the markers around the document.
TEST(NestingLimitFilterTests, FilterImageCountsTheReferencesAroundItsDocument) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  const auto chain = [](int length) {
    return Chain(Kind::Marker, "c", length, ImageWithFilterImage(40));
  };
  const std::string use = Use(Kind::Marker, "c");
  CompareBitmapToBitmap(Draw(chain(24) + use), Draw(Square("white")), "at_limit",
                        PixelmatchIdentityParams());
  CompareBitmapToBitmap(Draw(chain(25) + use), Draw(""), "past_limit", PixelmatchIdentityParams());
  CompareBitmapToBitmap(Draw(chain(23) + MaskedSquare(use)), Draw(Square("lime")),
                        "in_mask_at_limit", PixelmatchIdentityParams());
  CompareBitmapToBitmap(Draw(chain(24) + MaskedSquare(use)), Draw(""), "in_mask_past_limit",
                        PixelmatchIdentityParams());
}

/// The upper half draws the document too deep, so its filter image is empty. The lower half draws
/// the same document without markers around it.
TEST(NestingLimitFilterTests, EmptyFilterImageIsNotUsedAgain) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  const std::string image = ImageWithFilterImage(40);
  CompareBitmapToBitmap(
      Draw(Chain(Kind::Marker, "c", 25, image) + Halves(Use(Kind::Marker, "c"), image)),
      Draw(Halves("", Square("white"))), "lower_half", PixelmatchIdentityParams());
}

/// One half of the document draws an embedded document too deep, and the other one draws the same
/// document without markers around it. The stored filter image of one half must not show up in the
/// other one, in either order and in later frames.
TEST(NestingLimitFilterTests, StoredFilterImageIsNotUsedPastTheLimit) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  const std::string image = ImageWithFilterImage(40);
  const std::string chain = Chain(Kind::Marker, "c", 25, image);
  const std::string deep = Use(Kind::Marker, "c");
  SVGDocument deepLast = Parse(chain + Halves(image, deep));
  SVGDocument deepFirst = Parse(chain + Halves(deep, image));
  const RendererBitmap upper = Draw(Halves(Square("white"), ""));
  const RendererBitmap lower = Draw(Halves("", Square("white")));
  Renderer deepLastRenderer;
  Renderer deepFirstRenderer;
  for (int frame = 0; frame < 3; ++frame) {
    SCOPED_TRACE(testing::Message() << "frame " << frame);
    deepLastRenderer.draw(deepLast);
    CompareBitmapToBitmap(deepLastRenderer.takeSnapshot(), upper, "deep_last",
                          PixelmatchIdentityParams());
    deepFirstRenderer.draw(deepFirst);
    CompareBitmapToBitmap(deepFirstRenderer.takeSnapshot(), lower, "deep_first",
                          PixelmatchIdentityParams());
  }
}

/// A mask at the nesting limit hides its element in each frame, also if the filter image that it
/// lost is stored for another place.
TEST(NestingLimitFilterTests, MaskHidesItsElementInEachFrame) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  const std::string image = ImageWithFilterImage(40);
  SVGDocument document = Parse(Chain(Kind::Marker, "c", 24, image) +
                               Halves(MaskedSquare(Use(Kind::Marker, "c")), image));
  const RendererBitmap expected = Draw(Halves("", Square("white")));
  Renderer renderer;
  for (int frame = 0; frame < 3; ++frame) {
    SCOPED_TRACE(testing::Message() << "frame " << frame);
    renderer.draw(document);
    CompareBitmapToBitmap(renderer.takeSnapshot(), expected, "mask_hides",
                          PixelmatchIdentityParams());
  }
}

TEST(NestingLimitFallbackTests, PatternPastTheLimitUsesItsFallback) {
  CompareBitmapToBitmap(
      Draw(Define(Kind::Pattern, "end", Square("red")) +
           Chain(Kind::Pattern, "c", 64, Square("url(#end) green")) + Use(Kind::Pattern, "c")),
      Draw(Square("green")), "fallback", PixelmatchIdentityParams());
}

/// A white square with two mask layers. Each has a `<mask>` with a white square of its own.
std::string SquareWithTwoMasks() {
  std::string result;
  for (const std::string_view name : {"a", "b"}) {
    result += Define(Kind::Mask, std::string(name),
                     "<rect class=\"maskContent\" width=\"64\" height=\"64\" fill=\"white\"/>");
  }
  return result +
         "<rect width=\"64\" height=\"64\" fill=\"white\" style=\"mask: url(#a), url(#b)\"/>";
}

/// Draws \p document and returns how many squares in the masks of \ref SquareWithTwoMasks the
/// renderer got.
int CountMaskContent(SVGDocument document) {
  Renderer renderer;
  renderer.draw(document);
  int count = 0;
  for (const auto& [entity, instance] :
       document.registry().view<const components::RenderingInstanceComponent>().each()) {
    for (SVGElement square : document.querySelectorAll(".maskContent")) {
      count += static_cast<int>(square.unsafeEntityHandle().entity() == instance.dataEntity);
    }
  }
  return count;
}

TEST(NestingLimitMaskLayersTests, TwoMasksPastTheLimitAreNotPrepared) {
  // The two masks are next to each other, so they count as one level.
  const auto chain = [](int length) {
    return Chain(Kind::Pattern, "c", length, SquareWithTwoMasks()) + Use(Kind::Pattern, "c");
  };
  CompareBitmapToBitmap(Draw(chain(63)), Draw(Square("white")), "at_limit",
                        PixelmatchIdentityParams());
  EXPECT_THAT(CountMaskContent(Parse(chain(63))), Eq(2)) << "at_limit";
  CompareBitmapToBitmap(Draw(chain(64)), Draw(""), "past_limit", PixelmatchIdentityParams());
  EXPECT_THAT(CountMaskContent(Parse(chain(64))), Eq(0)) << "past_limit";

  const auto masked = [](int length) {
    return Chain(Kind::Pattern, "c", length, SquareWithTwoMasks()) +
           MaskedSquare(Use(Kind::Pattern, "c"));
  };
  CompareBitmapToBitmap(Draw(masked(62)), Draw(Square("lime")), "in_mask_at_limit",
                        PixelmatchIdentityParams());
  EXPECT_THAT(CountMaskContent(Parse(masked(62))), Eq(2)) << "in_mask_at_limit";
  CompareBitmapToBitmap(Draw(masked(63)), Draw(""), "in_mask_past_limit",
                        PixelmatchIdentityParams());
  EXPECT_THAT(CountMaskContent(Parse(masked(63))), Eq(0)) << "in_mask_past_limit";
}

}  // namespace
}  // namespace donner::svg
