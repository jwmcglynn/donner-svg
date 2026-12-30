/// @file
/// CSS filter functions such as `blur()` and `drop-shadow()` in documents whose user space is not
/// the pixel grid of the canvas. A filter function has no authored filter region, so it must cover
/// all the filtered content that the canvas shows.
///
/// SPEC: https://drafts.csswg.org/filter-effects-1/#filter-region-for-shorthands

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <ostream>
#include <string>
#include <string_view>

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
};

RendererBitmap Render(std::string_view content, std::string_view filterAttribute,
                      std::string_view viewBox) {
  constexpr std::string_view kPlaceholder = "$F";
  std::string markup(content);
  for (std::size_t at = markup.find(kPlaceholder); at != std::string::npos;
       at = markup.find(kPlaceholder, at + filterAttribute.size())) {
    markup.replace(at, kPlaceholder.size(), filterAttribute);
  }
  SVGDocument document = instantiateSubtree(markup, {}, Vector2i(64, 64));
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

INSTANTIATE_TEST_SUITE_P(Scenes, FilterFunctionRegion, testing::ValuesIn(kScenes), SceneName);

}  // namespace
}  // namespace donner::svg
