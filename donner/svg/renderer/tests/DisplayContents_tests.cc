/// @file
/// `display: contents` takes the box of an SVG element away. A container, a `<use>` and a `<tspan>`
/// then show their content in their place; any other element is not drawn. Each case renders a
/// document and compares it with one that states the expected result directly.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <string_view>

#include "donner/base/ParseWarningSink.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/DonnerController.h"
#include "donner/svg/SVG.h"
#include "donner/svg/renderer/Renderer.h"

namespace donner::svg {
namespace {

using editor::tests::CompareBitmapToBitmap;
using editor::tests::IdentityMismatchCount;
using editor::tests::PixelmatchIdentityParams;

/// Definitions that the cases below use.
constexpr std::string_view kDefinitions =
    "<defs>"
    "<clipPath id='clip'><rect width='5' height='5'/></clipPath>"
    "<mask id='mask'><rect width='5' height='5' fill='white'/></mask>"
    "<filter id='blur'><feGaussianBlur stdDeviation='3'/></filter>"
    "<rect id='box' width='20' height='20'/>"
    "<symbol id='symbol' viewBox='0 0 10 10'><rect width='5' height='5'/></symbol>"
    "<path id='curve' d='M 4 60 L 60 20'/>"
    "</defs>";

/// Parses a 64x64 document around \p body. A parse error fails the test and returns no document.
std::optional<SVGDocument> Parse(std::string_view body, std::string_view rootStyle = "") {
  const std::string source =
      "<svg xmlns='http://www.w3.org/2000/svg' width='64' height='64' font-size='24' style='" +
      std::string(rootStyle) + "'>" + std::string(kDefinitions) + std::string(body) + "</svg>";
  ParseWarningSink warnings;
  auto parsed = parser::SVGParser::ParseSVG(source, warnings);
  if (parsed.hasError()) {
    ADD_FAILURE() << "Parse error: " << parsed.error();
    return std::nullopt;
  }
  return std::move(parsed.result());
}

/// The rendered frame of \p body, or an empty bitmap after a parse error.
RendererBitmap Render(std::string_view body, std::string_view rootStyle = "") {
  std::optional<SVGDocument> document = Parse(body, rootStyle);
  if (!document) {
    return {};
  }
  Renderer renderer;
  renderer.draw(*document);
  return renderer.takeSnapshot();
}

struct Case {
  const char* label;
  std::string_view contents;  //!< A body with `display: contents`.
  std::string_view expected;  //!< The body that must give the same picture.
};

void PrintTo(const Case& testCase, std::ostream* os) {
  *os << testCase.label;
}

class DisplayContentsShown : public testing::TestWithParam<Case> {};
class DisplayContentsHidden : public testing::TestWithParam<Case> {};

TEST_P(DisplayContentsShown, DrawsTheContentInPlaceOfTheElement) {
  const RendererBitmap expected = Render(GetParam().expected);
  // Premise: the content paints pixels.
  ASSERT_THAT(IdentityMismatchCount(expected, Render(""), GetParam().label), testing::Gt(0));
  CompareBitmapToBitmap(Render(GetParam().contents), expected, GetParam().label,
                        PixelmatchIdentityParams());
}

INSTANTIATE_TEST_SUITE_P(
    Containers, DisplayContentsShown,
    testing::Values(
        Case{"group_transform",
             "<g style='display: contents' transform='translate(30 5) rotate(10)'>"
             "<rect width='20' height='20'/></g>",
             "<rect width='20' height='20'/>"},
        Case{"group_css_transform",
             "<g style='display: contents; transform: scale(2)'><rect width='20' height='20'/></g>",
             "<rect width='20' height='20'/>"},
        Case{"group_opacity",
             "<g style='display: contents; opacity: 0'><rect width='20' height='20'/></g>",
             "<rect width='20' height='20'/>"},
        Case{"group_clip_mask_filter",
             "<g style='display: contents; clip-path: url(#clip); mask: url(#mask); "
             "filter: url(#blur)'><rect width='20' height='20'/></g>",
             "<rect width='20' height='20'/>"},
        Case{"group_blend_mode",
             "<rect width='40' height='40' fill='lime'/>"
             "<g style='display: contents; mix-blend-mode: difference'>"
             "<rect width='20' height='20' fill='blue'/></g>",
             "<rect width='40' height='40' fill='lime'/>"
             "<rect width='20' height='20' fill='blue'/>"},
        Case{"group_isolation",
             "<rect width='40' height='40' fill='lime'/><g style='display: contents; isolation: "
             "isolate'><rect width='20' height='20' fill='blue' style='mix-blend-mode: "
             "difference'/></g>",
             "<rect width='40' height='40' fill='lime'/><rect width='20' height='20' fill='blue' "
             "style='mix-blend-mode: difference'/>"},
        Case{"group_inherited_properties",
             "<g style='display: contents; fill: green; color: red; stroke: currentColor'>"
             "<rect x='4' y='4' width='20' height='20'/></g>",
             "<rect x='4' y='4' width='20' height='20' fill='green' stroke='red'/>"},
        Case{"group_content_keeps_its_own_effects",
             "<g style='display: contents; opacity: 0'><g transform='translate(9 9)' opacity='.5'>"
             "<rect width='20' height='20'/></g></g>",
             "<g transform='translate(9 9)' opacity='.5'><rect width='20' height='20'/></g>"},
        Case{"nested_groups",
             "<g transform='translate(9 9)'><g style='display: contents' transform='scale(3)'>"
             "<g style='display: contents' transform='scale(3)'><rect width='20' height='20'/></g>"
             "</g></g>",
             "<g transform='translate(9 9)'><rect width='20' height='20'/></g>"},
        Case{"link_transform",
             "<a style='display: contents; opacity: 0' transform='translate(30 5)'>"
             "<rect width='20' height='20'/></a>",
             "<rect width='20' height='20'/>"},
        Case{"nested_svg_viewport",
             "<svg style='display: contents; opacity: 0' x='30' y='30' width='4' height='4' "
             "viewBox='0 0 100 100'><rect width='20' height='20'/></svg>",
             "<rect width='20' height='20'/>"},
        Case{"nested_svg_without_size",
             "<svg style='display: contents' width='0' height='0'><rect width='20' height='20'/>"
             "</svg>",
             "<rect width='20' height='20'/>"},
        Case{"nested_svg_percentages",
             "<svg style='display: contents' width='10' height='10' viewBox='0 0 8 8'>"
             "<rect width='50%' height='50%'/></svg>",
             "<rect width='50%' height='50%'/>"},
        Case{"use_position",
             "<use href='#box' x='30' y='30' transform='scale(2)' style='display: contents; "
             "opacity: 0; fill: green'/>",
             "<use href='#box' fill='green'/>"},
        Case{"use_of_symbol",
             "<use href='#symbol' x='30' y='30' width='40' height='40' style='display: contents'/>",
             "<use href='#symbol' width='40' height='40'/>"},
        Case{"symbol_in_use",
             "<symbol id='s' viewBox='0 0 10 10' style='display: contents'>"
             "<rect width='5' height='5'/></symbol><use href='#s' width='40' height='40'/>",
             "<use href='#symbol' width='40' height='40'/>"},
        Case{"group_in_use",
             "<defs><g id='g' style='display: contents' transform='scale(4)'>"
             "<rect width='10' height='10'/></g></defs><use href='#g' x='9'/>",
             "<rect x='9' width='10' height='10'/>"},
        Case{"group_in_mask",
             "<mask id='m'><g style='display: contents' transform='translate(90)'>"
             "<rect width='10' height='10' fill='white'/></g></mask>"
             "<rect width='40' height='40' mask='url(#m)'/>",
             "<mask id='m'><rect width='10' height='10' fill='white'/></mask>"
             "<rect width='40' height='40' mask='url(#m)'/>"},
        Case{"pattern",
             "<pattern id='p' style='display: contents' width='1' height='1'>"
             "<rect width='64' height='64' fill='green'/></pattern>"
             "<rect width='40' height='40' fill='url(#p)'/>",
             "<pattern id='p' width='1' height='1'><rect width='64' height='64' fill='green'/>"
             "</pattern><rect width='40' height='40' fill='url(#p)'/>"}),
    [](const auto& info) { return info.param.label; });

INSTANTIATE_TEST_SUITE_P(
    Text, DisplayContentsShown,
    testing::Values(
        Case{"span_inherited_fill",
             "<text y='40'>A<tspan style='display: contents; fill: green'>B</tspan></text>",
             "<text y='40'>A<tspan fill='green'>B</tspan></text>"},
        Case{"span_position",
             "<text y='40'>A<tspan style='display: contents' x='40' y='60' dx='5' dy='-5' "
             "rotate='45'>B</tspan></text>",
             "<text y='40'>A<tspan>B</tspan></text>"},
        Case{"span_position_of_the_parent",
             "<text y='40'><tspan dx='0 9' rotate='0 20'>A<tspan style='display: contents' dx='30' "
             "rotate='45'>B</tspan></tspan></text>",
             "<text y='40'><tspan dx='0 9' rotate='0 20'>A<tspan>B</tspan></tspan></text>"},
        Case{"span_text_length",
             "<text y='40'><tspan style='display: contents' textLength='60'>AB</tspan></text>",
             "<text y='40'><tspan>AB</tspan></text>"},
        Case{"span_text_length_in_span",
             "<text y='40'><tspan textLength='60'>A<tspan style='display: contents' "
             "textLength='40'>BC</tspan></tspan></text>",
             "<text y='40'><tspan textLength='60'>A<tspan>BC</tspan></tspan></text>"},
        Case{"span_text_length_right_to_left",
             "<text x='60' y='40' direction='rtl' unicode-bidi='bidi-override'>A<tspan "
             "style='display: contents' textLength='40'>BC</tspan></text>",
             "<text x='60' y='40' direction='rtl' unicode-bidi='bidi-override'>A<tspan>BC</tspan>"
             "</text>"},
        Case{"span_text_length_in_span_right_to_left",
             "<text x='60' y='40' direction='rtl' unicode-bidi='bidi-override'><tspan "
             "textLength='60'>A<tspan style='display: contents' textLength='40'>BC</tspan></tspan>"
             "</text>",
             "<text x='60' y='40' direction='rtl' unicode-bidi='bidi-override'><tspan "
             "textLength='60'>A<tspan>BC</tspan></tspan></text>"},
        Case{"span_text_length_around_span_right_to_left",
             "<text x='60' y='40' direction='rtl' unicode-bidi='bidi-override'><tspan "
             "style='display: contents' textLength='60'>A<tspan textLength='40'>BC</tspan></tspan>"
             "</text>",
             "<text x='60' y='40' direction='rtl' unicode-bidi='bidi-override'><tspan>A<tspan "
             "textLength='40'>BC</tspan></tspan></text>"},
        Case{"span_baseline_shift",
             "<text y='40'>A<tspan style='display: contents; baseline-shift: 10px'>B</tspan>"
             "</text>",
             "<text y='40'>A<tspan>B</tspan></text>"},
        Case{"span_baseline_shift_around_span",
             "<text y='40'>A<tspan baseline-shift='10'><tspan style='display: contents'>B</tspan>"
             "</tspan></text>",
             "<text y='40'>A<tspan baseline-shift='10'>B</tspan></text>"},
        Case{"span_effects",
             "<text y='40'>A<tspan style='display: contents; opacity: 0; clip-path: url(#clip); "
             "filter: url(#blur)'>B</tspan></text>",
             "<text y='40'>A<tspan>B</tspan></text>"},
        Case{"link_in_text",
             "<text y='40'>A<a style='display: contents; opacity: 0' x='50'>B</a></text>",
             "<text y='40'>A<tspan>B</tspan></text>"}),
    [](const auto& info) { return info.param.label; });

TEST_P(DisplayContentsHidden, DrawsNothing) {
  CompareBitmapToBitmap(Render(GetParam().contents), Render(GetParam().expected), GetParam().label,
                        PixelmatchIdentityParams());
}

INSTANTIATE_TEST_SUITE_P(
    Elements, DisplayContentsHidden,
    testing::Values(
        Case{"rect", "<rect style='display: contents' width='20' height='20'/>", ""},
        Case{"path", "<path style='display: contents' d='M 0 0 H 20 V 20 Z'/>", ""},
        Case{"text", "<text style='display: contents' y='40'>A</text>", ""},
        Case{"text_with_span", "<text style='display: contents' y='40'>A<tspan>B</tspan></text>",
             ""},
        Case{"switch", "<switch style='display: contents'><rect width='20' height='20'/></switch>",
             ""},
        Case{"text_path",
             "<text y='40'><textPath style='display: contents' href='#curve'>AB</textPath></text>",
             ""},
        Case{"image",
             "<image style='display: contents' width='20' height='20' href=\"data:image/svg+xml,"
             "%3Csvg xmlns='http://www.w3.org/2000/svg'%3E%3Crect width='20' height='20'/%3E"
             "%3C/svg%3E\"/>",
             ""},
        Case{"symbol_outside_use",
             "<symbol style='display: contents'><rect width='20' height='20'/></symbol>", ""},
        Case{"inherited_by_a_shape",
             "<g style='display: contents'><rect style='display: inherit' width='20' height='20'/>"
             "</g>",
             ""},
        Case{"shape_in_clip_path",
             "<clipPath id='c'><rect style='display: contents' width='20' height='20'/></clipPath>"
             "<rect width='40' height='40' clip-path='url(#c)'/>",
             ""},
        Case{"inside_a_hidden_group",
             "<g display='none'><g style='display: contents'><rect width='20' height='20'/></g>"
             "</g>",
             ""}),
    [](const auto& info) { return info.param.label; });

TEST(DisplayContentsTests, OutermostSvgIsNotDrawn) {
  constexpr std::string_view kShape = "<rect width='20' height='20'/>";
  CompareBitmapToBitmap(Render(kShape, "display: contents"), Render(kShape, "display: none"),
                        "outermost_svg", PixelmatchIdentityParams());
}

TEST(DisplayContentsTests, FollowsAStyleChange) {
  constexpr std::string_view kShape = "<rect width='20' height='20'/>";
  const RendererBitmap inPlace = Render(kShape);
  const RendererBitmap moved = Render("<rect x='30' width='20' height='20' opacity='.5'/>");

  std::optional<SVGDocument> document =
      Parse("<g id='g' transform='translate(30)' opacity='.5'><rect width='20' height='20'/></g>");
  ASSERT_THAT(document, testing::Ne(std::nullopt));
  std::optional<SVGElement> group = document->querySelector("#g");
  ASSERT_THAT(group, testing::Ne(std::nullopt));

  Renderer renderer;
  renderer.draw(*document);
  CompareBitmapToBitmap(renderer.takeSnapshot(), moved, "change_before",
                        PixelmatchIdentityParams());

  group->setStyle("display: contents");
  renderer.draw(*document);
  CompareBitmapToBitmap(renderer.takeSnapshot(), inPlace, "change_to_contents",
                        PixelmatchIdentityParams());

  group->setStyle("display: inline");
  renderer.draw(*document);
  CompareBitmapToBitmap(renderer.takeSnapshot(), moved, "change_back", PixelmatchIdentityParams());
}

TEST(DisplayContentsTests, NestedSvgFollowsAStyleChange) {
  constexpr std::string_view kNested =
      "<svg id='nested' x='30' y='30' width='20' height='20' viewBox='0 0 10 10'>"
      "<rect width='5' height='5'/></svg>";
  const RendererBitmap inViewport = Render(kNested);
  const RendererBitmap inPlace = Render("<rect width='5' height='5'/>");
  // Premise: the viewport moves the content.
  ASSERT_THAT(IdentityMismatchCount(inViewport, inPlace, "nested_premise"), testing::Gt(0));

  std::optional<SVGDocument> document = Parse(kNested);
  ASSERT_THAT(document, testing::Ne(std::nullopt));
  std::optional<SVGElement> nested = document->querySelector("#nested");
  ASSERT_THAT(nested, testing::Ne(std::nullopt));

  Renderer renderer;
  renderer.draw(*document);
  CompareBitmapToBitmap(renderer.takeSnapshot(), inViewport, "nested_before",
                        PixelmatchIdentityParams());

  nested->setStyle("display: contents");
  renderer.draw(*document);
  CompareBitmapToBitmap(renderer.takeSnapshot(), inPlace, "nested_to_contents",
                        PixelmatchIdentityParams());

  nested->setStyle("display: inline");
  renderer.draw(*document);
  CompareBitmapToBitmap(renderer.takeSnapshot(), inViewport, "nested_back",
                        PixelmatchIdentityParams());
}

TEST(DisplayContentsTests, HitTestFindsTheContentInPlace) {
  std::optional<SVGDocument> document = Parse(
      "<g id='group' transform='translate(30)'><rect id='first' width='20' height='10'/></g>"
      "<svg id='nested' x='30' y='30' width='20' height='20' viewBox='0 0 10 10'>"
      "<rect id='second' y='10' width='20' height='10'/></svg>");
  ASSERT_THAT(document, testing::Ne(std::nullopt));
  document->querySelector("#group")->setStyle("display: contents");
  document->querySelector("#nested")->setStyle("display: contents");

  DonnerController controller(*document);
  const auto hit = [&controller](double x, double y) -> std::string {
    const std::optional<SVGGraphicsElement> element = controller.findIntersecting(Vector2d(x, y));
    return element ? std::string(element->id()) : "nothing";
  };
  EXPECT_THAT(hit(10, 5), testing::Eq("first"));
  EXPECT_THAT(hit(40, 5), testing::Eq("nothing"));
  EXPECT_THAT(hit(10, 15), testing::Eq("second"));
  EXPECT_THAT(hit(40, 40), testing::Eq("nothing"));

  document->querySelector("#group")->setStyle("display: inline");
  EXPECT_THAT(hit(10, 5), testing::Eq("nothing"));
  EXPECT_THAT(hit(40, 5), testing::Eq("first"));
}

TEST(DisplayContentsTests, BoundingBoxLeavesTheBoxOfTheElementOut) {
  std::optional<SVGDocument> document = Parse(
      "<g id='outer'><g style='display: contents' transform='translate(30)'>"
      "<rect width='20' height='10'/></g><svg style='display: contents' x='40' width='5' "
      "height='5'><rect y='10' width='20' height='10'/></svg></g>");
  ASSERT_THAT(document, testing::Ne(std::nullopt));
  const auto outer = document->querySelector("#outer")->cast<SVGGraphicsElement>();
  EXPECT_THAT(outer.getBBox(), testing::Eq(Box2d::FromXYWH(0, 0, 20, 20)));
  EXPECT_THAT(outer.getBBox({.clipped = true}), testing::Eq(Box2d::FromXYWH(0, 0, 20, 20)));
}

TEST(DisplayContentsTests, ComputedValue) {
  std::optional<SVGDocument> document = Parse(
      "<g class='contents'/><a class='contents'/><svg class='contents'/><use class='contents'/>"
      "<text><tspan class='contents'/><textPath class='none'/></text>"
      "<rect class='none'/><circle class='none'/><text class='none'/><image class='none'/>"
      "<switch class='none'/><symbol class='none'/><linearGradient class='none'/>"
      "<style>.contents, .none { display: contents }</style>",
      "display: contents");
  ASSERT_THAT(document, testing::Ne(std::nullopt));
  EXPECT_THAT(document->svgElement().getComputedStyle().display.get(),
              testing::Optional(Display::None));
  for (const std::string_view expected : {"contents", "none"}) {
    std::size_t count = 0;
    for (const SVGElement& element : document->querySelectorAll("." + std::string(expected))) {
      ++count;
      EXPECT_THAT(testing::PrintToString(element.getComputedStyle().display.get().value()),
                  testing::Eq(expected))
          << element.type();
    }
    EXPECT_THAT(count, testing::Gt(4u));
  }
}

}  // namespace
}  // namespace donner::svg
