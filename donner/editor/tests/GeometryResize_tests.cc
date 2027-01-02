#include "donner/editor/GeometryResize.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>
#include <initializer_list>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/MathUtils.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/Transform.h"
#include "donner/svg/AllSVGElements.h"
#include "donner/svg/parser/SVGParser.h"

namespace donner::editor {
namespace {

using testing::ElementsAre;
using testing::Eq;
using testing::Ne;
using testing::Optional;

svg::SVGDocument ParseSvg(std::string_view content) {
  ParseWarningSink sink;
  const std::string source =
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 100">)svg" +
      std::string(content) + "</svg>";
  auto result = svg::parser::SVGParser::ParseSVG(source, sink);
  EXPECT_FALSE(result.hasError()) << result.error();
  return std::move(result).result();
}

/// Begin a resize of the element with the id or class `target`.
std::optional<GeometryResize> BeginResize(svg::SVGDocument& document) {
  const std::optional<svg::SVGElement> target = document.querySelector(".target");
  if (!target.has_value()) {
    ADD_FAILURE() << "no element with the class 'target'";
    return std::nullopt;
  }
  return GeometryResize::Begin(document, *target);
}

/// The attributes of the element with the class `target` after \p newLocalFromOldLocal.
std::optional<std::vector<GeometryAttribute>> Resize(std::string_view content,
                                                     const Transform2d& newLocalFromOldLocal) {
  svg::SVGDocument document = ParseSvg(content);
  const std::optional<GeometryResize> resize = BeginResize(document);
  return resize.has_value() ? resize->attributesAfter(newLocalFromOldLocal) : std::nullopt;
}

/// Whether the geometry of the element with the class `target` can be resized at all.
bool CanBegin(std::string_view content) {
  svg::SVGDocument document = ParseSvg(content);
  return BeginResize(document).has_value();
}

auto Is(std::string_view name, std::string_view value) {
  return Eq(GeometryAttribute{std::string(name), std::string(value)});
}

auto IsAbsent(std::string_view name) {
  return Eq(GeometryAttribute{std::string(name), std::nullopt});
}

Transform2d ScaleAround(const Vector2d& anchor, const Vector2d& scale) {
  return Transform2d::Translate(-anchor) * Transform2d::Scale(scale) *
         Transform2d::Translate(anchor);
}

TEST(GeometryResizeTest, RectScalesItsEdges) {
  EXPECT_THAT(
      Resize(R"svg(<rect class="target" x="10" y="20" width="30" height="40" rx="5"/>)svg",
             ScaleAround({10, 20}, {2, 3})),
      Optional(ElementsAre(Is("x", "10"), Is("y", "20"), Is("width", "60"), Is("height", "120"))));
}

TEST(GeometryResizeTest, FlippedRectKeepsPositiveSize) {
  EXPECT_THAT(
      Resize(R"svg(<rect class="target" x="10" y="20" width="30" height="40"/>)svg",
             ScaleAround({10, 20}, {-2, 0.5})),
      Optional(ElementsAre(Is("x", "-50"), Is("y", "20"), Is("width", "60"), Is("height", "20"))));
}

TEST(GeometryResizeTest, AbsentPositionIsWrittenOnlyWhenItMoves) {
  constexpr std::string_view kRect = R"svg(<rect class="target" width="30" height="40"/>)svg";
  EXPECT_THAT(
      Resize(kRect, Transform2d::Scale(2, 2)),
      Optional(ElementsAre(IsAbsent("x"), IsAbsent("y"), Is("width", "60"), Is("height", "80"))));
  EXPECT_THAT(
      Resize(kRect, ScaleAround({30, 0}, {2, 1})),
      Optional(ElementsAre(Is("x", "-30"), IsAbsent("y"), Is("width", "60"), Is("height", "40"))));
}

TEST(GeometryResizeTest, UnchangedValueKeepsItsText) {
  EXPECT_THAT(Resize(R"svg(<rect class="target" x=" 10.0 " y="2e1" width="30" height="40.50"/>)svg",
                     ScaleAround({10, 20}, {2, 1})),
              Optional(ElementsAre(Is("x", " 10.0 "), Is("y", "2e1"), Is("width", "60"),
                                   Is("height", "40.50"))));
}

TEST(GeometryResizeTest, UnitsStay) {
  // 50% of a width of 200 is 100, and 1in is 96.
  EXPECT_THAT(Resize(R"svg(<rect class="target" x="5%" y="10px" width="50%" height="1in"/>)svg",
                     ScaleAround({0, 0}, {1.5, 2})),
              Optional(ElementsAre(Is("x", "7.5%"), Is("y", "20px"), Is("width", "75%"),
                                   Is("height", "2in"))));
  EXPECT_THAT(
      Resize(R"svg(<rect class="target" font-size="10" width="2em" height="40"/>)svg",
             Transform2d::Scale(2, 1)),
      Optional(ElementsAre(IsAbsent("x"), IsAbsent("y"), Is("width", "4em"), Is("height", "40"))));
}

TEST(GeometryResizeTest, RoundingIsNotWritten) {
  // The same scale seen through a rotated and scaled parent carries rounding in every term.
  const Transform2d documentFromLocal =
      Transform2d::Scale(0.3, 0.3) * Transform2d::Rotate(0.7) * Transform2d::Translate(0.1, 0.7);
  const Transform2d newLocalFromOldLocal =
      documentFromLocal * ScaleAround({12.3, 4.56}, {3, 3}) * documentFromLocal.inverse();
  const std::optional<std::vector<GeometryAttribute>> result =
      Resize(R"svg(<rect class="target" width="10" height="20"/>)svg", newLocalFromOldLocal);
  ASSERT_THAT(result, Optional(testing::SizeIs(4)));
  EXPECT_THAT((*result)[2], Is("width", "30"));
  EXPECT_THAT((*result)[3], Is("height", "60"));
}

TEST(GeometryResizeTest, CircleTakesOnlyAnEvenScale) {
  constexpr std::string_view kCircle = R"svg(<circle class="target" cx="50" cy="40" r="10"/>)svg";
  EXPECT_THAT(Resize(kCircle, ScaleAround({40, 30}, {3, 3})),
              Optional(ElementsAre(Is("cx", "70"), Is("cy", "60"), Is("r", "30"))));
  EXPECT_THAT(Resize(kCircle, ScaleAround({40, 30}, {-3, 3})),
              Optional(ElementsAre(Is("cx", "10"), Is("cy", "60"), Is("r", "30"))));
  EXPECT_THAT(Resize(kCircle, ScaleAround({40, 30}, {3, 2})), Eq(std::nullopt));
}

TEST(GeometryResizeTest, EllipseScalesEachRadius) {
  EXPECT_THAT(
      Resize(R"svg(<ellipse class="target" cx="50" cy="40" rx="20" ry="10"/>)svg",
             ScaleAround({30, 30}, {2, 3})),
      Optional(ElementsAre(Is("cx", "70"), Is("cy", "60"), Is("rx", "40"), Is("ry", "30"))));
}

TEST(GeometryResizeTest, AutomaticRadiusIsWrittenOnlyWhenTheEllipseIsStretched) {
  constexpr std::string_view kEllipse = R"svg(<ellipse class="target" rx="20" ry="auto"/>)svg";
  EXPECT_THAT(
      Resize(kEllipse, Transform2d::Scale(2, 2)),
      Optional(ElementsAre(IsAbsent("cx"), IsAbsent("cy"), Is("rx", "40"), Is("ry", "auto"))));
  EXPECT_THAT(
      Resize(kEllipse, Transform2d::Scale(2, 3)),
      Optional(ElementsAre(IsAbsent("cx"), IsAbsent("cy"), Is("rx", "40"), Is("ry", "60"))));
}

TEST(GeometryResizeTest, LineTakesEveryMapping) {
  constexpr std::string_view kLine = R"svg(<line class="target" x1="10" y1="20" x2="30"/>)svg";
  EXPECT_THAT(
      Resize(kLine, Transform2d::Scale(2, 3)),
      Optional(ElementsAre(Is("x1", "20"), Is("y1", "60"), Is("x2", "60"), IsAbsent("y2"))));
  EXPECT_THAT(
      Resize(kLine, Transform2d::SkewX(std::atan(0.5))),
      Optional(ElementsAre(Is("x1", "20"), Is("y1", "20"), Is("x2", "30"), IsAbsent("y2"))));
}

TEST(GeometryResizeTest, PointsKeepTheirSeparators) {
  EXPECT_THAT(Resize(R"svg(<polyline class="target" points=" 0,10  20 , 30&#10;40 50 "/>)svg",
                     Transform2d::Scale(2, 3)),
              Optional(ElementsAre(Is("points", " 0,30  40 , 90\n80 150 "))));
  EXPECT_THAT(Resize(R"svg(<polygon class="target" points="0,0 10,0 10,20"/>)svg",
                     Transform2d::Scale(1, 2)),
              Optional(ElementsAre(Is("points", "0,0 10,0 10,40"))));
}

TEST(GeometryResizeTest, PointsWithoutSeparatorsStayApart) {
  // "10-20" and ".5.5" are two numbers each, and must stay so after the sign or the zero changes.
  EXPECT_THAT(
      Resize(R"svg(<polyline class="target" points="10-20 .5.5"/>)svg", Transform2d::Scale(2, -2)),
      Optional(ElementsAre(Is("points", "20 40 1-1"))));
  EXPECT_THAT(
      Resize(R"svg(<polyline class="target" points="10-20 .5.5"/>)svg", Transform2d::Scale(2, 1)),
      Optional(ElementsAre(Is("points", "20-20 1 .5"))));
}

TEST(GeometryResizeTest, StyledGeometryIsWrittenAsInlineStyle) {
  EXPECT_THAT(
      Resize(R"svg(<style>.target { width: 30px; height: 50% }</style>
                        <rect class="target" x="10" width="99" style="fill: red"/>)svg",
             Transform2d::Scale(2, 1)),
      Optional(ElementsAre(Is("x", "20"), IsAbsent("y"), Is("style", "fill: red; width: 60px"))));
}

TEST(GeometryResizeTest, UnchangedStyleKeepsItsText) {
  constexpr std::string_view kRect =
      R"svg(<rect class="target" height="10" style=" width:30px;;fill:red "/>)svg";
  EXPECT_THAT(Resize(kRect, Transform2d::Scale(1, 2)),
              Optional(ElementsAre(IsAbsent("x"), IsAbsent("y"), Is("height", "20"),
                                   Is("style", " width:30px;;fill:red "))));
}

TEST(GeometryResizeTest, StartAttributesAreThoseOfTheDocument) {
  svg::SVGDocument document = ParseSvg(
      R"svg(<rect class="target" x=" 1 " width="30" height="40" transform="scale(2)"/>)svg");
  const std::optional<GeometryResize> resize = BeginResize(document);
  ASSERT_THAT(resize, Ne(std::nullopt));
  EXPECT_THAT(resize->startAttributes(),
              ElementsAre(Is("x", " 1 "), IsAbsent("y"), Is("width", "30"), Is("height", "40")));
  EXPECT_THAT(resize->attributesAfter(Transform2d()), Optional(resize->startAttributes()));
}

struct ContentCase {
  std::string_view name;
  std::string_view content;

  friend std::ostream& operator<<(std::ostream& os, const ContentCase& value) {
    return os << value.name;
  }
};

std::string CaseName(const testing::TestParamInfo<ContentCase>& info) {
  return std::string(info.param.name);
}

class GeometryResizeStaysBehindTest : public testing::TestWithParam<ContentCase> {};

TEST_P(GeometryResizeStaysBehindTest, IsResizedByItsTransform) {
  EXPECT_FALSE(CanBegin(GetParam().content)) << GetParam().content;
}

constexpr ContentCase kStaysBehind[] = {
    {"Path", R"svg(<path class="target" d="M 0 0 H 10 V 10 Z"/>)svg"},
    {"Group", R"svg(<g class="target"><rect width="10" height="10"/></g>)svg"},
    {"Text", R"svg(<text class="target">Text</text>)svg"},
    {"NotDrawn", R"svg(<rect class="target" width="0" height="10"/>)svg"},
    {"SinglePoint", R"svg(<polyline class="target" points="1,2"/>)svg"},
    {"BrokenPoints", R"svg(<polyline class="target" points="1,2 3,4 5"/>)svg"},
    {"Calc", R"svg(<rect class="target" width="calc(10px + 5%)" height="10"/>)svg"},
    {"StyleCalc", R"svg(<rect class="target" style="width: calc(10px + 5%)" height="10"/>)svg"},
    {"Important", R"svg(<style>rect { width: 20px !important }</style>
                         <rect class="target" height="10"/>)svg"},
    {"AnimatedSize", R"svg(<rect class="target" width="10" height="10">
                              <animate attributeName="width" to="20" dur="1s"/></rect>)svg"},
    {"AnimatedByReference", R"svg(<rect class="target" id="a" width="10" height="10"/>
                                   <set href="#a" attributeName="x" to="20"/>)svg"},
    {"AnimatedTransform", R"svg(<rect class="target" width="10" height="10">
            <animateTransform attributeName="transform" type="scale" to="2" dur="1s"/></rect>)svg"},
    {"AnimatedMotion", R"svg(<rect class="target" width="10" height="10">
                                <animateMotion path="M0,0 L10,10" dur="1s"/></rect>)svg"},
    {"Use", R"svg(<rect class="target" id="a" width="10" height="10"/><use href="#a"/>)svg"},
    {"Pattern", R"svg(<pattern id="p" width="1" height="1"/>
                       <rect class="target" width="10" height="10" fill="url(#p)"/>)svg"},
    {"UserSpaceGradient", R"svg(<linearGradient id="g" gradientUnits="userSpaceOnUse"/>
            <rect class="target" width="10" height="10" fill="url(#g)"/>)svg"},
    {"UserSpaceGradientTemplate",
     R"svg(<linearGradient id="t" gradientUnits="userSpaceOnUse"/><linearGradient id="g" href="#t"/>
            <rect class="target" width="10" height="10" stroke="url(#g)"/>)svg"},
    {"GradientInOtherFile",
     R"svg(<rect class="target" width="10" height="10" fill="url(other.svg#g)"/>)svg"},
    {"ClipPath", R"svg(<clipPath id="c"><rect width="5" height="5"/></clipPath>
                        <rect class="target" width="10" height="10" clip-path="url(#c)"/>)svg"},
    {"ClipShape",
     R"svg(<rect class="target" width="10" height="10" style="clip-path: circle(4px)"/>)svg"},
    {"Mask", R"svg(<mask id="m"><rect width="5" height="5"/></mask>
                    <rect class="target" width="10" height="10" mask="url(#m)"/>)svg"},
    {"FilterRegion",
     R"svg(<filter id="f" filterUnits="userSpaceOnUse"><feGaussianBlur stdDeviation="1"/></filter>
            <rect class="target" width="10" height="10" filter="url(#f)"/>)svg"},
    {"FilterPrimitiveRegion",
     R"svg(<filter id="f"><feFlood x="1" width="5"/></filter>
            <rect class="target" width="10" height="10" filter="url(#f)"/>)svg"},
    {"FilterRegionOfTemplate",
     R"svg(<filter id="t" filterUnits="userSpaceOnUse"><feGaussianBlur stdDeviation="1"/></filter>
            <filter id="f" href="#t"/>
            <rect class="target" width="10" height="10" filter="url(#f)"/>)svg"},
    {"FilterPrimitiveRegionOfTemplate",
     R"svg(<filter id="t"><feFlood x="1" width="5"/></filter><filter id="f" href="#t"/>
            <rect class="target" width="10" height="10" filter="url(#f)"/>)svg"},
    {"FilterRegionOfSecondTemplate",
     R"svg(<filter id="u" filterUnits="userSpaceOnUse"/><filter id="t" href="#u"/>
            <filter id="f" href="#t"><feGaussianBlur stdDeviation="1"/></filter>
            <rect class="target" width="10" height="10" filter="url(#f)"/>)svg"},
    {"FilterWithMissingTemplate",
     R"svg(<filter id="f" href="#none"><feGaussianBlur stdDeviation="1"/></filter>
            <rect class="target" width="10" height="10" filter="url(#f)"/>)svg"},
    {"FilterTemplatesInALoop",
     R"svg(<filter id="t" href="#f"/>
            <filter id="f" href="#t"><feGaussianBlur stdDeviation="1"/></filter>
            <rect class="target" width="10" height="10" filter="url(#f)"/>)svg"},
    {"OriginInTheShape", R"svg(<rect class="target" width="10" height="10" transform="rotate(30)"
            style="transform-box: fill-box; transform-origin: 50% 50%"/>)svg"},
    {"FilterPointLight",
     R"svg(<filter id="f"><feDiffuseLighting><fePointLight x="5" z="9"/></feDiffuseLighting></filter>
            <rect class="target" width="10" height="10" filter="url(#f)"/>)svg"},
    {"FilterSpotLight",
     R"svg(<filter id="f"><feSpecularLighting><feSpotLight z="9"/></feSpecularLighting></filter>
            <rect class="target" width="10" height="10" filter="url(#f)"/>)svg"},
    {"FilterTurbulence", R"svg(<filter id="f"><feTurbulence baseFrequency="0.1"/></filter>
            <rect class="target" width="10" height="10" filter="url(#f)"/>)svg"},
    {"FilterImage", R"svg(<circle id="i" r="5"/><filter id="f"><feImage href="#i"/></filter>
            <rect class="target" width="10" height="10" filter="url(#f)"/>)svg"},
    {"ClipPathWithClipPath",
     R"svg(<clipPath id="d"><rect width="5" height="5"/></clipPath>
            <clipPath id="c" clipPathUnits="objectBoundingBox" clip-path="url(#d)">
              <rect width="1" height="1"/></clipPath>
            <rect class="target" width="10" height="10" clip-path="url(#c)"/>)svg"},
    {"ClipPathContentWithClipPath",
     R"svg(<clipPath id="d"><rect width="5" height="5"/></clipPath>
            <clipPath id="c" clipPathUnits="objectBoundingBox">
              <rect width="1" height="1" clip-path="url(#d)"/></clipPath>
            <rect class="target" width="10" height="10" clip-path="url(#c)"/>)svg"},
    {"MaskWithClipPath",
     R"svg(<clipPath id="d"><rect width="5" height="5"/></clipPath>
            <mask id="m" maskContentUnits="objectBoundingBox" clip-path="url(#d)">
              <rect width="1" height="1"/></mask>
            <rect class="target" width="10" height="10" mask="url(#m)"/>)svg"},
    {"MaskWithMask",
     R"svg(<mask id="n"><rect width="5" height="5"/></mask>
            <mask id="m" maskContentUnits="objectBoundingBox" mask="url(#n)">
              <rect width="1" height="1"/></mask>
            <rect class="target" width="10" height="10" mask="url(#m)"/>)svg"},
};

INSTANTIATE_TEST_SUITE_P(Cases, GeometryResizeStaysBehindTest, testing::ValuesIn(kStaysBehind),
                         CaseName);

class GeometryResizeFollowsTest : public testing::TestWithParam<ContentCase> {};

TEST_P(GeometryResizeFollowsTest, IsResizedByItsGeometry) {
  EXPECT_TRUE(CanBegin(GetParam().content)) << GetParam().content;
}

constexpr ContentCase kFollows[] = {
    {"Transform", R"svg(<rect class="target" width="10" height="10" transform="rotate(30)"/>)svg"},
    {"UnusedId", R"svg(<rect class="target" id="a" width="10" height="10"/>)svg"},
    {"AnimatedColor", R"svg(<rect class="target" width="10" height="10">
                               <animate attributeName="fill" to="red" dur="1s"/></rect>)svg"},
    {"AnimatedParent", R"svg(<g><animateTransform attributeName="transform" type="scale" to="2"
            dur="1s"/><rect class="target" width="10" height="10"/></g>)svg"},
    {"Filter", R"svg(<filter id="f"><feGaussianBlur stdDeviation="1"/></filter>
                      <rect class="target" width="10" height="10" filter="url(#f)"/>)svg"},
    {"FilterDistantLight",
     R"svg(<filter id="f"><feDiffuseLighting><feDistantLight azimuth="45"/></feDiffuseLighting>
            </filter><rect class="target" width="10" height="10" filter="url(#f)"/>)svg"},
    {"MissingPaint",
     R"svg(<rect class="target" width="10" height="10" fill="url(#none) red"/>)svg"},
    {"ViewBoxOrigin", R"svg(<rect class="target" width="10" height="10" transform="rotate(30)"
            style="transform-origin: 50% 50%"/>)svg"},
    {"DashesAndMarkers", R"svg(<marker id="m"/><line class="target" x2="10" y2="10"
            stroke="red" stroke-dasharray="2 1" marker-end="url(#m)"/>)svg"},
};

INSTANTIATE_TEST_SUITE_P(Cases, GeometryResizeFollowsTest, testing::ValuesIn(kFollows), CaseName);

TEST(GeometryResizeTest, PaintOnTheBoundingBoxFollowsOnlyAPositiveScale) {
  for (
      const std::string_view content : std::initializer_list<std::string_view>{
          R"svg(<linearGradient id="g"/>
              <polygon class="target" points="0,0 10,0 10,10" fill="url(#g)"/>)svg",
          R"svg(<clipPath id="c" clipPathUnits="objectBoundingBox"><rect width="1" height="1"/>
              </clipPath><polygon class="target" points="0,0 10,0 10,10" clip-path="url(#c)"/>)svg",
          R"svg(<mask id="m" maskContentUnits="objectBoundingBox"><rect width="1" height="1"/></mask>
              <polygon class="target" points="0,0 10,0 10,10" mask="url(#m)"/>)svg",
          R"svg(<filter id="f" x="0" width="0.5"><feFlood/></filter>
              <polygon class="target" points="0,0 10,0 10,10" filter="url(#f)"/>)svg"}) {
    SCOPED_TRACE(content);
    EXPECT_THAT(Resize(content, Transform2d::Scale(2, 1)),
                Optional(ElementsAre(Is("points", "0,0 20,0 20,10"))));
    EXPECT_THAT(Resize(content, Transform2d::Scale(-2, 1)), Eq(std::nullopt));
    EXPECT_THAT(Resize(content, Transform2d::SkewX(0.5)), Eq(std::nullopt));
  }
}

TEST(GeometryResizeTest, StretchedRotatedRectNeedsItsTransform) {
  constexpr std::string_view kRect = R"svg(<rect class="target" width="10" height="20"/>)svg";
  const Transform2d turnedFromLocal = Transform2d::Rotate(0.5);
  EXPECT_THAT(Resize(kRect, turnedFromLocal * Transform2d::Scale(2, 1) * turnedFromLocal.inverse()),
              Eq(std::nullopt));
  const Transform2d quarterTurnedFromLocal = Transform2d::Rotate(MathConstants<double>::kPi / 2);
  EXPECT_THAT(
      Resize(kRect,
             quarterTurnedFromLocal * Transform2d::Scale(2, 1) * quarterTurnedFromLocal.inverse()),
      Optional(ElementsAre(IsAbsent("x"), IsAbsent("y"), Is("width", "10"), Is("height", "40"))));
}

}  // namespace
}  // namespace donner::editor
