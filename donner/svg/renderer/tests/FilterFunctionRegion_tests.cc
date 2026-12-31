/// @file
/// CSS filter functions such as `blur()` and `drop-shadow()` on content in a scaled user space, and
/// near or outside the canvas. A filter function has no authored filter region, so its input and
/// output must reach as far as the function draws.
///
/// SPEC: https://drafts.csswg.org/filter-effects-1/#filter-region-for-shorthands

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>

#include "donner/svg/renderer/tests/ImageComparisonTestFixture.h"
#include "donner/svg/renderer/tests/RendererTestBackend.h"
#include "donner/svg/renderer/tests/RgbaTestMatchers.h"
#include "donner/svg/tests/ParserTestUtils.h"

namespace donner::svg {
namespace {

/// Content with a list of filter functions, and the primitives that draw the same picture in a
/// `<filter>` whose region covers all of it.
struct Scene {
  std::string_view name;
  std::string_view content;       //!< Contains `$F` where the filter applies.
  std::string_view functions;     //!< Value of the `filter` property.
  std::string_view primitives;    //!< Children of the `<filter>`.
  std::string_view viewBox = {};  //!< `viewBox` of the root, or empty for none.

  friend void PrintTo(const Scene& scene, std::ostream* os) { *os << scene.name; }
};

std::string SceneName(const testing::TestParamInfo<Scene>& info) {
  return std::string(info.param.name);
}

constexpr std::string_view kShadowToTheRight =
    R"svg(<feDropShadow dx="24" dy="0" stdDeviation="0" flood-color="blue"/>)svg";
constexpr std::string_view kBlur = R"svg(<feGaussianBlur stdDeviation="4"/>)svg";

constexpr Scene kScenes[] = {
    {"ViewBoxThatShrinks",
     R"svg(<rect x="160" y="160" width="64" height="64" fill="seagreen" $F/>)svg", "blur(8px)",
     R"svg(<feGaussianBlur stdDeviation="8"/>)svg", "0 0 256 256"},
    {"ColorFunctionInAViewBoxThatShrinks",
     R"svg(<rect x="160" y="160" width="64" height="64" fill="seagreen" $F/>)svg", "grayscale(1)",
     R"svg(<feColorMatrix type="saturate" values="0"/>)svg", "0 0 256 256"},
    {"ViewBoxThatEnlarges", R"svg(<rect x="6" y="6" width="4" height="4" fill="seagreen" $F/>)svg",
     "blur(1px)", R"svg(<feGaussianBlur stdDeviation="1"/>)svg", "0 0 16 16"},
    {"ViewBoxWithAnOffset",
     R"svg(<rect x="124" y="124" width="16" height="16" fill="seagreen" $F/>)svg", "blur(4px)",
     kBlur, "100 100 64 64"},
    {"ScaledGroupInsideTheCanvas",
     R"svg(<g transform="scale(0.5)">
             <rect x="80" y="80" width="24" height="24" fill="seagreen" $F/></g>)svg",
     "blur(4px)", kBlur},
    {"TranslatedGroupInsideTheCanvas",
     R"svg(<g transform="translate(40 40)">
             <rect x="-28" y="-28" width="16" height="16" fill="seagreen" $F/></g>)svg",
     "blur(4px)", kBlur},
    {"InTheMiddle", R"svg(<rect x="24" y="24" width="16" height="16" fill="seagreen" $F/>)svg",
     "blur(2px) drop-shadow(4px 4px 0 blue)",
     R"svg(<feGaussianBlur stdDeviation="2"/>
           <feDropShadow dx="4" dy="4" stdDeviation="0" flood-color="blue"/>)svg"},
    {"ShadowFromTheLeft",
     R"svg(<rect x="-20" y="24" width="16" height="16" fill="seagreen" $F/>)svg",
     "drop-shadow(24px 0 0 blue)", kShadowToTheRight},
    {"ShadowFromTheRight",
     R"svg(<rect x="68" y="24" width="16" height="16" fill="seagreen" $F/>)svg",
     "drop-shadow(-24px 0 0 blue)",
     R"svg(<feDropShadow dx="-24" dy="0" stdDeviation="0" flood-color="blue"/>)svg"},
    {"ShadowFromTheTop",
     R"svg(<rect x="24" y="-20" width="16" height="16" fill="seagreen" $F/>)svg",
     "drop-shadow(0 24px 0 blue)",
     R"svg(<feDropShadow dx="0" dy="24" stdDeviation="0" flood-color="blue"/>)svg"},
    {"ShadowFromTheBottom",
     R"svg(<rect x="24" y="68" width="16" height="16" fill="seagreen" $F/>)svg",
     "drop-shadow(0 -24px 0 blue)",
     R"svg(<feDropShadow dx="0" dy="-24" stdDeviation="0" flood-color="blue"/>)svg"},
    {"BlurFromTheLeft", R"svg(<rect x="-20" y="16" width="18" height="32" fill="seagreen" $F/>)svg",
     "blur(4px)", kBlur},
    {"BlurFromTheRight", R"svg(<rect x="66" y="16" width="18" height="32" fill="seagreen" $F/>)svg",
     "blur(4px)", kBlur},
    {"BlurFromTheTop", R"svg(<rect x="16" y="-20" width="32" height="18" fill="seagreen" $F/>)svg",
     "blur(4px)", kBlur},
    {"BlurFromTheBottom",
     R"svg(<rect x="16" y="66" width="32" height="18" fill="seagreen" $F/>)svg", "blur(4px)",
     kBlur},
    {"BlurAcrossACorner",
     R"svg(<rect x="-20" y="-20" width="40" height="40" fill="seagreen" $F/>)svg", "blur(4px)",
     kBlur},
    {"BlurredShadowFromFarOutside",
     R"svg(<rect x="-60" y="24" width="16" height="16" fill="seagreen" $F/>)svg",
     "drop-shadow(80px 0 3px blue)",
     R"svg(<feDropShadow dx="80" dy="0" stdDeviation="3" flood-color="blue"/>)svg"},
    {"BlurredShadowBesideTheEdge",
     R"svg(<rect x="2" y="24" width="16" height="16" fill="seagreen" $F/>)svg",
     "drop-shadow(6px 0 3px blue)",
     R"svg(<feDropShadow dx="6" dy="0" stdDeviation="3" flood-color="blue"/>)svg"},
    {"ShadowOfAShadow", R"svg(<rect x="-36" y="24" width="16" height="16" fill="seagreen" $F/>)svg",
     "drop-shadow(20px 0 0 blue) drop-shadow(20px 0 0 red)",
     R"svg(<feDropShadow dx="20" dy="0" stdDeviation="0" flood-color="blue"/>
           <feDropShadow dx="20" dy="0" stdDeviation="0" flood-color="red"/>)svg"},
    {"ShadowOfABlur", R"svg(<rect x="-30" y="24" width="16" height="16" fill="seagreen" $F/>)svg",
     "blur(2px) drop-shadow(34px 0 0 blue)",
     R"svg(<feGaussianBlur stdDeviation="2"/>
           <feDropShadow dx="34" dy="0" stdDeviation="0" flood-color="blue"/>)svg"},
    {"FunctionsAroundAReference",
     R"svg(<filter id="move" filterUnits="userSpaceOnUse" x="-200" y="-200" width="464"
                   height="464" color-interpolation-filters="sRGB"><feOffset dy="4"/></filter>
           <rect x="-36" y="20" width="16" height="16" fill="seagreen" $F/>)svg",
     "drop-shadow(20px 0 0 blue) url(#move) drop-shadow(20px 0 0 red)",
     R"svg(<feDropShadow dx="20" dy="0" stdDeviation="0" flood-color="blue"/>
           <feOffset dy="4"/>
           <feDropShadow dx="20" dy="0" stdDeviation="0" flood-color="red"/>)svg"},
    {"ScaledGroup",
     R"svg(<g transform="scale(0.5)">
             <rect x="-40" y="48" width="32" height="32" fill="seagreen" $F/></g>)svg",
     "drop-shadow(48px 0 0 blue)",
     R"svg(<feDropShadow dx="48" dy="0" stdDeviation="0" flood-color="blue"/>)svg"},
    {"TranslatedGroup",
     R"svg(<g transform="translate(-50 0)">
             <rect x="30" y="24" width="16" height="16" fill="seagreen" $F/></g>)svg",
     "drop-shadow(24px 0 0 blue)", kShadowToTheRight},
    {"RotatedGroup",
     R"svg(<g transform="rotate(30)">
             <rect x="-20" y="24" width="16" height="16" fill="seagreen" $F/></g>)svg",
     "drop-shadow(40px 0 0 blue)",
     R"svg(<feDropShadow dx="40" dy="0" stdDeviation="0" flood-color="blue"/>)svg"},
    {"FilteredChildOfAFilteredGroup",
     R"svg(<g $F><rect x="-44" y="24" width="16" height="16" fill="seagreen" $F/></g>)svg",
     "drop-shadow(24px 0 0 blue)", kShadowToTheRight},
    {"GroupWithOneChildOutside",
     R"svg(<g $F><rect x="40" y="40" width="16" height="16" fill="seagreen"/>
             <rect x="-20" y="8" width="16" height="16" fill="orange"/></g>)svg",
     "drop-shadow(24px 0 0 blue)", kShadowToTheRight},
    {"LayersInAGroup",
     R"svg(<mask id="k"><rect x="-64" width="128" height="64" fill="white"/></mask>
           <g $F><g opacity="0.5"><rect x="-20" y="8" width="16" height="16" fill="seagreen"/>
               <rect x="-16" y="12" width="16" height="16" fill="orange"/></g>
             <rect x="-20" y="40" width="16" height="16" fill="seagreen" mask="url(#k)"/></g>)svg",
     "drop-shadow(24px 0 0 blue)", kShadowToTheRight},
    {"TextOutside", R"svg(<text x="-22" y="40" font-size="24" fill="seagreen" $F>O</text>)svg",
     "drop-shadow(24px 0 0 blue)", kShadowToTheRight},
    {"TextShadowNearerThanItsText",
     R"svg(<g $F><text x="-122" y="40" font-size="24" fill="seagreen"
                       style="text-shadow: 100px 0 orange">O</text></g>)svg",
     "drop-shadow(24px 0 0 blue)", kShadowToTheRight},
    {"UnderlineFarBelowItsText",
     R"svg(<g $F><text x="-22" y="-60" font-size="24" fill="seagreen"
                       style="text-decoration: underline; text-underline-offset: 100px">O</text>
           </g>)svg",
     "drop-shadow(24px 0 0 blue)", kShadowToTheRight},
    {"MarkerAcrossTheEdge",
     R"svg(<marker id="m" markerUnits="userSpaceOnUse" markerWidth="16" markerHeight="16">
             <rect width="16" height="16" fill="orange"/></marker>
           <path d="M-12 24 H-11" stroke="none" fill="none" marker-start="url(#m)" $F/>)svg",
     "drop-shadow(24px 0 0 blue)", kShadowToTheRight},
};

RendererBitmap Render(std::string_view content, std::string_view filterAttribute,
                      std::string_view viewBox, Vector2i size = Vector2i(64, 64)) {
  constexpr std::string_view kPlaceholder = "$F";
  std::string markup(content);
  for (std::size_t at = markup.find(kPlaceholder); at != std::string::npos;
       at = markup.find(kPlaceholder, at + filterAttribute.size())) {
    markup.replace(at, kPlaceholder.size(), filterAttribute);
  }
  SVGDocument document = instantiateSubtree(markup, {}, size);
  if (!viewBox.empty()) {
    document.svgElement().setAttribute("viewBox", viewBox);
  }
  return RenderDocumentWithActiveBackend(document);
}

class FilterFunctionRegion : public testing::TestWithParam<Scene> {};

TEST_P(FilterFunctionRegion, MatchesAFilterElementWithALargeRegion) {
  const Scene& scene = GetParam();
  const std::string definition =
      R"svg(<filter id="reference" filterUnits="userSpaceOnUse" x="-200" y="-200" width="464"
                    height="464" color-interpolation-filters="sRGB">)svg" +
      std::string(scene.primitives) + "</filter>";
  const RendererBitmap expected =
      Render(definition + std::string(scene.content), "filter=\"url(#reference)\"", scene.viewBox);
  ASSERT_THAT(test::CountNonTransparentPixels(expected), testing::Gt(0u))
      << "the reference draws nothing";

  const RendererBitmap actual = Render(
      scene.content, "style=\"filter: " + std::string(scene.functions) + "\"", scene.viewBox);
  ExpectBitmapsIdentical(actual, expected, "filter_function_region_" + std::string(scene.name));
}

/// An element whose picture is partly or completely outside the canvas on the left.
struct ElementAtTheEdge {
  std::string_view name;
  std::string_view attributes;
  std::string_view filter;    //!< Value of its `filter` property.
  std::string_view expected;  //!< What it looks like in a group with a shadow to the right.

  friend void PrintTo(const ElementAtTheEdge& element, std::ostream* os) { *os << element.name; }
};

constexpr ElementAtTheEdge kElementsAtTheEdge[] = {
    {"PartlyOutside", R"svg(x="-12" y="24" width="24" height="16")svg", "none",
     R"svg(<rect x="12" y="24" width="24" height="16" fill="blue"/>
           <rect y="24" width="12" height="16" fill="green"/>)svg"},
    {"WithAShadowOutside", R"svg(x="40" y="24" width="16" height="16")svg",
     "drop-shadow(-60px 0 0 orange)",
     R"svg(<rect x="4" y="24" width="16" height="16" fill="blue"/>
           <rect x="40" y="24" width="16" height="16" fill="green"/>)svg"},
    {"MovedOutside", R"svg(x="40" y="24" width="16" height="16")svg", "url(#left)",
     R"svg(<rect x="4" y="24" width="16" height="16" fill="blue"/>)svg"},
};

/// A mask that shows everything.
struct FullMask {
  std::string_view name;
  std::string_view style;

  friend void PrintTo(const FullMask& mask, std::ostream* os) { *os << mask.name; }
};

constexpr FullMask kFullMasks[] = {
    {"OneMask", "mask-image: url(#all)"},
    {"TwoLayers", "mask-image: url(#all), none"},
    {"IntersectedLayers", "mask-image: url(#all), url(#all); mask-composite: intersect"},
    {"GradientWithoutAClip", "mask-image: linear-gradient(white, white); mask-clip: no-clip"},
};

class FilterFunctionRegionMasks
    : public testing::TestWithParam<std::tuple<ElementAtTheEdge, FullMask>> {};

/// The mask of an element must cover all that the filter of a group around it moves into view, also
/// what the filter of the element draws outside the bounding box of the element.
TEST_P(FilterFunctionRegionMasks, CoverWhatTheShadowOfAGroupMovesIntoView) {
  const auto& [element, mask] = GetParam();
  const std::string content = R"svg(
      <filter id="left" filterUnits="userSpaceOnUse" x="-100" y="-100" width="264" height="264">
        <feOffset dx="-60"/></filter>
      <mask id="all" maskUnits="userSpaceOnUse" x="-64" y="-64" width="192" height="192">
        <rect x="-64" y="-64" width="192" height="192" fill="white"/></mask>
      <g style="filter: drop-shadow(24px 0 0 blue)"><rect fill="green" )svg" +
                              std::string(element.attributes) +
                              " style=\"filter: " + std::string(element.filter) + "; " +
                              std::string(mask.style) + "\"/></g>";
  ExpectBitmapsIdentical(
      Render(content, "", {}), Render(element.expected, "", {}),
      "filter_function_region_masks_" + std::string(element.name) + "_" + std::string(mask.name));
}

/// The GPU renderer runs a filter in tiles of 512 pixels if its picture is larger than that. One
/// part of the shape is outside each edge of the canvas, and one lies across the tiles.
TEST(FilterFunctionRegionLarge, BlurFromEverySideMatchesAFilterElement) {
  const Vector2i kSize(768, 576);
  constexpr std::string_view kContent =
      R"svg(<path d="M-20 160h16v40h-16z M200 -20h40v16h-40z M772 480h16v40h-16z
                     M600 580h40v16h-40z M340 250h220v200h-220z" fill="seagreen" $F/>)svg";
  const std::string definition =
      R"svg(<filter id="reference" filterUnits="userSpaceOnUse" x="-100" y="-100" width="968"
                    height="776" color-interpolation-filters="sRGB">
              <feGaussianBlur stdDeviation="8"/></filter>)svg";
  const RendererBitmap expected =
      Render(definition + std::string(kContent), "filter=\"url(#reference)\"", {}, kSize);
  const RendererBitmap actual = Render(kContent, "style=\"filter: blur(8px)\"", {}, kSize);
  EXPECT_THAT(test::PixelAt(expected, 1, 180)[3], testing::Gt(0)) << "left";
  EXPECT_THAT(test::PixelAt(expected, 766, 500)[3], testing::Gt(0)) << "right";
  EXPECT_THAT(test::PixelAt(expected, 220, 1)[3], testing::Gt(0)) << "top";
  EXPECT_THAT(test::PixelAt(expected, 620, 574)[3], testing::Gt(0)) << "bottom";
  ExpectBitmapsIdentical(actual, expected, "filter_function_region_large");
}

/// One element for each row of the canvas, all outside it, with their shadows inside.
TEST(FilterFunctionRegionMany, EveryShadowFromOutsideIsDrawn) {
  constexpr int kRows = 60;
  std::string content;
  std::string expectedContent;
  for (int row = 0; row < kRows; ++row) {
    const std::string position = "y=\"" + std::to_string(row) + "\" width=\"16\" height=\"1\"";
    content += "<rect x=\"-20\" fill=\"seagreen\" " + position + " $F/>";
    expectedContent += "<rect x=\"4\" fill=\"blue\" " + position + "/>";
  }
  const RendererBitmap expected = Render(expectedContent, "", {});
  const RendererBitmap actual = Render(content, "style=\"filter: drop-shadow(24px 0 0 blue)\"", {});
  ExpectBitmapsIdentical(actual, expected, "filter_function_region_many");
}

/// Side of a canvas where the limits of a frame are within reach of a few dozen elements.
constexpr int kLargeCanvas = 1024;

RendererBitmap RenderOnLargeCanvas(const std::string& content,
                                   Vector2i size = Vector2i(kLargeCanvas, kLargeCanvas)) {
  SVGDocument document = instantiateSubtree(content, {}, size);
  return RenderDocumentWithActiveBackend(document);
}

/// A frame has room for the work of 42 unblurred shadows on a canvas of this size. If the content
/// outside the canvas counted too, 34 of these would use up the frame. The offset is the largest
/// one within the limit of a filter, and one for which the tiles of the GPU renderer repeat no
/// pixels. Every shadow is drawn when the frame draws all of them, and also when the last one is
/// drawn alone. The next one is past the limit of the frame.
TEST(FilterFunctionRegionMany, ContentOutsideLeavesRoomForLaterFilters) {
  if (ActiveRendererBackend() == RendererBackend::TinySkia) {
    GTEST_SKIP() << "A smaller canvas tests the same limit of the CPU renderer";
  }
  constexpr int kShadows = 42;
  const auto shadow = [](int index) {
    return "<rect x=\"-256\" y=\"" + std::to_string(index * 16) +
           "\" width=\"16\" height=\"16\" style=\"filter: drop-shadow(256px 0 0 blue)\"/>";
  };
  std::string content;
  for (int i = 0; i <= kShadows; ++i) {
    content += shadow(i);
  }
  const RendererBitmap all = RenderOnLargeCanvas(content);
  const RendererBitmap alone = RenderOnLargeCanvas(shadow(kShadows - 1));
  for (int i = 0; i < kShadows; ++i) {
    EXPECT_THAT(test::PixelAt(all, 8, i * 16 + 8), testing::ElementsAre(0, 0, 255, 255))
        << "shadow " << i;
  }
  EXPECT_THAT(test::PixelAt(all, 8, kShadows * 16 + 8)[3], testing::Eq(0))
      << "Premise: the shadows fill the frame";
  EXPECT_THAT(test::PixelAt(alone, 8, kShadows * 16 - 8), testing::ElementsAre(0, 0, 255, 255));
}

/// Side of a small canvas for the CPU renderer.
constexpr int kSmallCanvas = 256;

/// A `<filter>` that costs 1047 units of work for each pixel of its region but runs fast, because
/// morphology counts with its largest radius. A frame may do 512 Mi units.
std::string CostlyFilter(std::string_view id, int x, int width, int height) {
  return "<filter id=\"" + std::string(id) + "\" filterUnits=\"userSpaceOnUse\" x=\"" +
         std::to_string(x) + "\" y=\"0\" width=\"" + std::to_string(width) + "\" height=\"" +
         std::to_string(height) + "\"><feMorphology operator=\"dilate\" radius=\"1\"/></filter>";
}

/// Seven costly filters on the whole canvas and one on 185 rows leave 6,971,648 units of the frame.
/// A shadow on the canvas costs 786,432 units, so there is room for eight. If the 48 columns
/// outside the canvas counted too, each would cost 933,888 or more, and the eighth would be
/// missing.
TEST(FilterFunctionRegionMany, ContentOutsideLeavesRoomForLaterFiltersOnTheCpu) {
  if (ActiveRendererBackend() != RendererBackend::TinySkia) {
    GTEST_SKIP() << "The GPU renderer rounds these rasters up to other sizes";
  }
  constexpr int kShadows = 8;
  std::string content = CostlyFilter("full", 0, kSmallCanvas, kSmallCanvas) +
                        CostlyFilter("part", 0, kSmallCanvas, 185);
  for (int i = 0; i < 8; ++i) {
    content += "<rect x=\"200\" width=\"8\" height=\"8\" filter=\"url(#" +
               std::string(i < 7 ? "full" : "part") + ")\"/>";
  }
  for (int i = 0; i <= kShadows; ++i) {
    content += "<rect x=\"-48\" y=\"" + std::to_string(i * 24) +
               "\" width=\"16\" height=\"16\" style=\"filter: drop-shadow(48px 0 0 blue)\"/>";
  }
  const RendererBitmap bitmap = RenderOnLargeCanvas(content, Vector2i(kSmallCanvas, kSmallCanvas));
  for (int i = 0; i < kShadows; ++i) {
    EXPECT_THAT(test::PixelAt(bitmap, 8, i * 24 + 8), testing::ElementsAre(0, 0, 255, 255))
        << "shadow " << i;
  }
  EXPECT_THAT(test::PixelAt(bitmap, 8, kShadows * 24 + 8)[3], testing::Eq(0))
      << "Premise: the filters fill the frame";
}

/// A group with \p inside and an element outside the canvas, whose shadow moves by \p offset pixels
/// to (8, 1008). With an offset of up to about a tenth of the canvas the group is drawn on a larger
/// raster. With more than a quarter that would cost too much, so it is drawn on the canvas alone.
std::string GroupAtTheEdge(int offset, const std::string& inside) {
  const std::string distance = std::to_string(offset);
  return "<g style=\"filter: drop-shadow(" + distance + "px 0 0 blue)\"><rect x=\"-" + distance +
         "\" y=\"1000\" width=\"16\" height=\"16\"/>" + inside + "</g>";
}

/// Whether the lime shadow around (\p x, \p y) is drawn, also at a lower resolution.
bool HasLimeShadow(const RendererBitmap& bitmap, int x, int y) {
  const std::array<uint8_t, 4> pixel = test::PixelAt(bitmap, x, y);
  return pixel[1] > 100 && pixel[3] > 100;
}

/// In the GPU renderer the memory of the group leaves room for a few filters inside it at full
/// resolution, and later ones run at a lower one, on a grid of pixels of 2 by 2, 4 by 4 and so on.
/// Each shadow covers 65 columns, from 501 to 565. An odd width cannot fill whole pixels of such a
/// grid, so it reaches into column 500 or 566, wherever the grid starts. At full resolution both
/// are empty. The filters at full resolution must be drawn although the raster of the group is
/// larger than the canvas.
TEST(FilterFunctionRegionMany, FiltersInAGroupFillTheFrame) {
  if (ActiveRendererBackend() == RendererBackend::TinySkia) {
    GTEST_SKIP() << "The CPU renderer has another limit, which has its own test";
  }
  constexpr int kInside = 8;
  std::string inside;
  for (int i = 0; i < kInside; ++i) {
    inside += "<rect x=\"301\" y=\"" + std::to_string(i * 24) +
              "\" width=\"65\" height=\"16\" style=\"filter: drop-shadow(200px 0 0 lime)\"/>";
  }
  const RendererBitmap enlarged = RenderOnLargeCanvas(GroupAtTheEdge(120, inside));
  const auto besideShadow = [&](int index) {
    const int y = index * 24 + 8;
    return std::array<int, 2>{test::PixelAt(enlarged, 500, y)[3],
                              test::PixelAt(enlarged, 566, y)[3]};
  };
  EXPECT_THAT(test::PixelAt(enlarged, 8, 1008), testing::ElementsAre(0, 0, 255, 255));
  for (int i = 0; i < kInside; ++i) {
    EXPECT_TRUE(HasLimeShadow(enlarged, 532, i * 24 + 8)) << "shadow " << i;
  }
  for (int i = 0; i < 5; ++i) {
    EXPECT_THAT(besideShadow(i), testing::Each(testing::Eq(0))) << "shadow " << i;
  }
  EXPECT_THAT(besideShadow(kInside - 1), testing::Contains(testing::Gt(0)))
      << "Premise: the filters fill the frame";
}

/// The work of a frame has room for a group and seven costly filters inside it on the canvas. If
/// the 40 columns outside the canvas counted too, the seventh would be missing.
TEST(FilterFunctionRegionMany, FiltersInAGroupFillTheFrameOnTheCpu) {
  if (ActiveRendererBackend() != RendererBackend::TinySkia) {
    GTEST_SKIP() << "The GPU renderer has another limit, which has its own test";
  }
  constexpr int kInside = 7;
  std::string content = CostlyFilter("costly", -64, kSmallCanvas + 64, kSmallCanvas) +
                        R"svg(<g style="filter: drop-shadow(40px 0 0 blue)">
              <rect x="-40" y="232" width="16" height="16"/>)svg";
  for (int i = 0; i <= kInside; ++i) {
    content += "<rect x=\"100\" y=\"" + std::to_string(i * 24) +
               "\" width=\"16\" height=\"16\" fill=\"lime\" filter=\"url(#costly)\"/>";
  }
  const RendererBitmap bitmap =
      RenderOnLargeCanvas(content + "</g>", Vector2i(kSmallCanvas, kSmallCanvas));
  EXPECT_THAT(test::PixelAt(bitmap, 8, 240), testing::ElementsAre(0, 0, 255, 255));
  for (int i = 0; i < kInside; ++i) {
    EXPECT_THAT(test::PixelAt(bitmap, 108, i * 24 + 8), testing::ElementsAre(0, 255, 0, 255))
        << "filter " << i;
  }
  EXPECT_THAT(test::PixelAt(bitmap, 108, kInside * 24 + 8)[3], testing::Eq(0))
      << "Premise: the filters fill the frame";
}

/// One filter may do 256 Mi units of work. 21 shadows on a canvas of this size stay just below
/// that, and would be above it on the raster of the group.
TEST(FilterFunctionRegionMany, FilterAtItsOwnLimitInAGroupIsDrawn) {
  std::string functions = "drop-shadow(200px 0 0 lime)";
  for (int i = 0; i < 20; ++i) {
    functions += " drop-shadow(0 0 0 lime)";
  }
  const std::string inside =
      "<rect x=\"300\" y=\"24\" width=\"64\" height=\"32\" style=\"filter: " + functions + "\"/>";
  const RendererBitmap onCanvas = RenderOnLargeCanvas(GroupAtTheEdge(300, inside));
  const RendererBitmap enlarged = RenderOnLargeCanvas(GroupAtTheEdge(120, inside));
  EXPECT_THAT(test::PixelAt(enlarged, 8, 1008), testing::ElementsAre(0, 0, 255, 255));
  EXPECT_TRUE(HasLimeShadow(onCanvas, 532, 40));
  EXPECT_TRUE(HasLimeShadow(enlarged, 532, 40));
}

/// A blur with two different deviations in a rotated child cannot run at a lower resolution, so it
/// is missing if its memory is refused. The GPU renderer cannot split the shadow of a group that
/// swaps the axes into tiles. On the canvas that shadow takes 174 of the 256 MiB that the filters
/// of a frame have, and the blur needs 48. If the content outside the canvas counted too, the
/// shadow would take 215 MiB.
TEST(FilterFunctionRegionMany, RotatedBlurInAGroupIsDrawn) {
  const Vector2i kSize(1920, 1080);
  const auto render = [&](int offset) {
    const std::string distance = std::to_string(offset);
    return RenderOnLargeCanvas(
        R"svg(<filter id="b" filterUnits="userSpaceOnUse" x="-290" y="-290" width="580"
                      height="580"><feGaussianBlur stdDeviation="4 8"/></filter>
              <g transform="matrix(0 1 1 0 0 0)" style="filter: drop-shadow(0 )svg" +
            distance + "px 0 blue)\"><rect x=\"1000\" y=\"-" + distance +
            R"svg(" width="16" height="16"/>
                <g transform="translate(540 960) rotate(30)">
                  <rect x="-32" y="-32" width="64" height="64" fill="lime" filter="url(#b)"/>
                </g></g>)svg",
        kSize);
  };
  const RendererBitmap onCanvas = render(600);
  const RendererBitmap enlarged = render(400);
  EXPECT_THAT(test::PixelAt(onCanvas, 8, 1008)[3], testing::Eq(0));
  EXPECT_THAT(test::PixelAt(enlarged, 8, 1008), testing::ElementsAre(0, 0, 255, 255));
  EXPECT_THAT(test::PixelAt(onCanvas, 960, 540)[1], testing::Gt(200));
  EXPECT_THAT(test::PixelAt(enlarged, 960, 540)[1], testing::Gt(200));
}

/// Layers in a group whose raster holds content outside the canvas are as large as that raster. A
/// frame has room for 64 surfaces of the size of this canvas, one of them the canvas itself, and
/// must still draw all the layers here.
TEST(FilterFunctionRegionMany, LayersInAGroupLeaveRoomForLaterElements) {
  constexpr int kLayersInGroup = 52;
  constexpr int kLayersAfterGroup = 10;
  const auto layer = [](int x, int y) {
    const std::string position = "x=\"" + std::to_string(x) + "\" y=\"" + std::to_string(y) + "\"";
    return "<g opacity=\"0.5\" fill=\"red\"><rect width=\"8\" height=\"8\" " + position +
           "/><rect width=\"4\" height=\"4\" " + position + "/></g>";
  };
  std::string content =
      R"svg(<g style="filter: drop-shadow(200px 0 0 blue)">
              <rect x="-200" y="500" width="16" height="16"/>)svg";
  for (int i = 0; i < kLayersInGroup; ++i) {
    content += layer(300, i * 16);
  }
  content += "</g>";
  for (int i = 0; i < kLayersAfterGroup; ++i) {
    content += layer(700, i * 16);
  }
  const RendererBitmap bitmap = RenderOnLargeCanvas(content);
  EXPECT_THAT(test::PixelAt(bitmap, 8, 508), testing::ElementsAre(0, 0, 255, 255));
  EXPECT_THAT(test::PixelAt(bitmap, 306, kLayersInGroup * 16 - 10)[3], testing::Gt(0))
      << "last layer in the group";
  EXPECT_THAT(test::PixelAt(bitmap, 706, kLayersAfterGroup * 16 - 10)[3], testing::Gt(0))
      << "last layer after the group";
}

INSTANTIATE_TEST_SUITE_P(Scenes, FilterFunctionRegion, testing::ValuesIn(kScenes), SceneName);
INSTANTIATE_TEST_SUITE_P(
    Masks, FilterFunctionRegionMasks,
    testing::Combine(testing::ValuesIn(kElementsAtTheEdge), testing::ValuesIn(kFullMasks)),
    [](const testing::TestParamInfo<FilterFunctionRegionMasks::ParamType>& info) {
      return std::string(std::get<0>(info.param).name) + "_" +
             std::string(std::get<1>(info.param).name);
    });

}  // namespace
}  // namespace donner::svg
