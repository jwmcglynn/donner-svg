/**
 * Tests for AttributeParser: verifies that XML attributes are correctly parsed and applied
 * to SVG elements across all element types.
 */

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <limits>
#include <optional>
#include <string>
#include <utility>

#include "donner/base/Length.h"
#include "donner/base/MathUtils.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/svg/SVGAElement.h"
#include "donner/svg/SVGCircleElement.h"
#include "donner/svg/SVGClipPathElement.h"
#include "donner/svg/SVGEllipseElement.h"
#include "donner/svg/SVGImageElement.h"
#include "donner/svg/SVGLineElement.h"
#include "donner/svg/SVGLinearGradientElement.h"
#include "donner/svg/SVGMarkerElement.h"
#include "donner/svg/SVGMaskElement.h"
#include "donner/svg/SVGPathElement.h"
#include "donner/svg/SVGPatternElement.h"
#include "donner/svg/SVGPolygonElement.h"
#include "donner/svg/SVGPolylineElement.h"
#include "donner/svg/SVGRadialGradientElement.h"
#include "donner/svg/SVGRectElement.h"
#include "donner/svg/SVGStopElement.h"
#include "donner/svg/SVGTSpanElement.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/SVGTextPathElement.h"
#include "donner/svg/SVGUseElement.h"
#include "donner/svg/components/animation/AnimateTransformComponent.h"
#include "donner/svg/components/animation/AnimateValueComponent.h"
#include "donner/svg/components/animation/AnimationTimingComponent.h"
#include "donner/svg/components/animation/SetAnimationComponent.h"
#include "donner/svg/components/text/TextPathComponent.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/parser/tests/AttributeParserTestUtils.h"

using testing::DoubleNear;
using testing::FloatNear;

namespace donner::svg::parser {

// --- Circle attributes ---

TEST(AttributeParserTest, CircleAttributes) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <circle id="c" cx="25" cy="30" r="15"/>
    </svg>
  )");

  auto circle = QueryElement<SVGCircleElement>(document, "#c");
  EXPECT_EQ(circle.cx(), Lengthd(25));
  EXPECT_EQ(circle.cy(), Lengthd(30));
  EXPECT_EQ(circle.r(), Lengthd(15));
}

TEST(AttributeParserTest, CirclePercentageAttributes) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 100">
      <circle id="c" cx="50%" cy="25%" r="10%"/>
    </svg>
  )");

  auto circle = QueryElement<SVGCircleElement>(document, "#c");
  EXPECT_EQ(circle.cx(), Lengthd(50, Lengthd::Unit::Percent));
  EXPECT_EQ(circle.cy(), Lengthd(25, Lengthd::Unit::Percent));
  EXPECT_EQ(circle.r(), Lengthd(10, Lengthd::Unit::Percent));
}

// --- Ellipse attributes ---

TEST(AttributeParserTest, EllipseAttributes) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <ellipse id="e" cx="50" cy="50" rx="30" ry="20"/>
    </svg>
  )");

  auto ellipse = QueryElement<SVGEllipseElement>(document, "#e");
  EXPECT_EQ(ellipse.cx(), Lengthd(50));
  EXPECT_EQ(ellipse.cy(), Lengthd(50));
  EXPECT_EQ(ellipse.rx(), Lengthd(30));
  EXPECT_EQ(ellipse.ry(), Lengthd(20));
}

// --- Rect attributes ---

TEST(AttributeParserTest, RectAttributes) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect id="r" x="10" y="20" width="80" height="60"/>
    </svg>
  )");

  auto rect = QueryElement<SVGRectElement>(document, "#r");
  EXPECT_EQ(rect.x(), Lengthd(10));
  EXPECT_EQ(rect.y(), Lengthd(20));
  EXPECT_EQ(rect.width(), Lengthd(80));
  EXPECT_EQ(rect.height(), Lengthd(60));
}

TEST(AttributeParserTest, RectRoundedCorners) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect id="r" x="0" y="0" width="100" height="100" rx="5" ry="10"/>
    </svg>
  )");

  auto rect = QueryElement<SVGRectElement>(document, "#r");
  ASSERT_TRUE(rect.rx().has_value());
  EXPECT_EQ(rect.rx().value(), Lengthd(5));
  ASSERT_TRUE(rect.ry().has_value());
  EXPECT_EQ(rect.ry().value(), Lengthd(10));
}

TEST(AttributeParserTest, RectNoRoundedCorners) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect id="r" x="0" y="0" width="100" height="100"/>
    </svg>
  )");

  auto rect = QueryElement<SVGRectElement>(document, "#r");
  EXPECT_FALSE(rect.rx().has_value());
  EXPECT_FALSE(rect.ry().has_value());
}

// --- Line attributes ---

TEST(AttributeParserTest, LineAttributes) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <line id="l" x1="10" y1="20" x2="90" y2="80"/>
    </svg>
  )");

  auto line = QueryElement<SVGLineElement>(document, "#l");
  EXPECT_EQ(line.x1(), Lengthd(10));
  EXPECT_EQ(line.y1(), Lengthd(20));
  EXPECT_EQ(line.x2(), Lengthd(90));
  EXPECT_EQ(line.y2(), Lengthd(80));
}

// --- Linear gradient attributes ---

TEST(AttributeParserTest, LinearGradientAttributes) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <linearGradient id="g" x1="0%" y1="0%" x2="100%" y2="100%">
          <stop offset="0" stop-color="red"/>
        </linearGradient>
      </defs>
    </svg>
  )");

  auto gradient = QueryElement<SVGLinearGradientElement>(document, "#g");
  ASSERT_TRUE(gradient.x1().has_value());
  EXPECT_EQ(gradient.x1().value(), Lengthd(0, Lengthd::Unit::Percent));
  ASSERT_TRUE(gradient.x2().has_value());
  EXPECT_EQ(gradient.x2().value(), Lengthd(100, Lengthd::Unit::Percent));
}

TEST(AttributeParserTest, LinearGradientCommonAttributes) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">
      <defs>
        <linearGradient id="base">
          <stop offset="0" stop-color="red"/>
        </linearGradient>
        <linearGradient id="g" gradientUnits="userSpaceOnUse" spreadMethod="reflect"
                        xlink:href="#base"/>
      </defs>
    </svg>
  )");

  auto gradient = QueryElement<SVGLinearGradientElement>(document, "#g");
  EXPECT_EQ(gradient.gradientUnits(), GradientUnits::UserSpaceOnUse);
  EXPECT_EQ(gradient.spreadMethod(), GradientSpreadMethod::Reflect);
  ASSERT_TRUE(gradient.href().has_value());
  EXPECT_EQ(gradient.href().value(), "#base");
}

// --- Radial gradient attributes ---

TEST(AttributeParserTest, RadialGradientAttributes) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <radialGradient id="g" cx="50%" cy="50%" r="40%" fx="30%" fy="30%">
          <stop offset="0" stop-color="white"/>
        </radialGradient>
      </defs>
    </svg>
  )");

  auto gradient = QueryElement<SVGRadialGradientElement>(document, "#g");
  ASSERT_TRUE(gradient.cx().has_value());
  EXPECT_EQ(gradient.cx().value(), Lengthd(50, Lengthd::Unit::Percent));
  ASSERT_TRUE(gradient.r().has_value());
  EXPECT_EQ(gradient.r().value(), Lengthd(40, Lengthd::Unit::Percent));
  ASSERT_TRUE(gradient.fx().has_value());
  EXPECT_EQ(gradient.fx().value(), Lengthd(30, Lengthd::Unit::Percent));
  ASSERT_TRUE(gradient.fy().has_value());
  EXPECT_EQ(gradient.fy().value(), Lengthd(30, Lengthd::Unit::Percent));
}

// --- Stop attributes ---

TEST(AttributeParserTest, StopOffsetNumber) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <linearGradient id="g">
          <stop id="s" offset="0.5" stop-color="red"/>
        </linearGradient>
      </defs>
    </svg>
  )");

  auto stop = QueryElement<SVGStopElement>(document, "#s");
  EXPECT_THAT(stop.offset(), FloatNear(0.5f, 0.001f));
}

TEST(AttributeParserTest, StopOffsetPercent) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <linearGradient id="g">
          <stop id="s" offset="75%" stop-color="blue"/>
        </linearGradient>
      </defs>
    </svg>
  )");

  auto stop = QueryElement<SVGStopElement>(document, "#s");
  EXPECT_THAT(stop.offset(), FloatNear(0.75f, 0.001f));
}

TEST(AttributeParserTest, StopOffsetClamped) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <linearGradient id="g">
          <stop id="s1" offset="2.0" stop-color="red"/>
          <stop id="s2" offset="-1.0" stop-color="blue"/>
        </linearGradient>
      </defs>
    </svg>
  )");

  auto stop1 = QueryElement<SVGStopElement>(document, "#s1");
  EXPECT_THAT(stop1.offset(), FloatNear(1.0f, 0.001f));

  auto stop2 = QueryElement<SVGStopElement>(document, "#s2");
  EXPECT_THAT(stop2.offset(), FloatNear(0.0f, 0.001f));
}

// --- Image attributes ---

TEST(AttributeParserTest, ImageAttributes) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink"
         viewBox="0 0 100 100">
      <image id="img" x="10" y="20" width="80" height="60" href="test.png"/>
    </svg>
  )");

  auto image = QueryElement<SVGImageElement>(document, "#img");
  EXPECT_EQ(image.x(), Lengthd(10));
  EXPECT_EQ(image.y(), Lengthd(20));
  ASSERT_TRUE(image.width().has_value());
  EXPECT_EQ(image.width().value(), Lengthd(80));
  ASSERT_TRUE(image.height().has_value());
  EXPECT_EQ(image.height().value(), Lengthd(60));
  EXPECT_EQ(image.href(), "test.png");
}

TEST(AttributeParserTest, ImagePreserveAspectRatio) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <image id="img" width="80" height="60" href="test.png"
             preserveAspectRatio="none"/>
    </svg>
  )");

  auto image = QueryElement<SVGImageElement>(document, "#img");
  EXPECT_EQ(image.preserveAspectRatio(), PreserveAspectRatio::None());
}

// --- Use element attributes ---

TEST(AttributeParserTest, UseAttributes) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 200">
      <defs>
        <rect id="template" width="50" height="50"/>
      </defs>
      <use id="u" x="10" y="20" href="#template"/>
    </svg>
  )");

  auto use = QueryElement<SVGUseElement>(document, "#u");
  EXPECT_EQ(use.x(), Lengthd(10));
  EXPECT_EQ(use.y(), Lengthd(20));
  EXPECT_EQ(use.href(), "#template");
}

// --- ClipPath attributes ---

TEST(AttributeParserTest, ClipPathUnitsUserSpaceOnUse) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <clipPath id="cp" clipPathUnits="userSpaceOnUse">
          <rect width="50" height="50"/>
        </clipPath>
      </defs>
    </svg>
  )");

  auto clipPath = QueryElement<SVGClipPathElement>(document, "#cp");
  EXPECT_EQ(clipPath.clipPathUnits(), ClipPathUnits::UserSpaceOnUse);
}

TEST(AttributeParserTest, ClipPathUnitsObjectBoundingBox) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <clipPath id="cp" clipPathUnits="objectBoundingBox">
          <rect width="1" height="1"/>
        </clipPath>
      </defs>
    </svg>
  )");

  auto clipPath = QueryElement<SVGClipPathElement>(document, "#cp");
  EXPECT_EQ(clipPath.clipPathUnits(), ClipPathUnits::ObjectBoundingBox);
}

// --- Mask attributes ---

TEST(AttributeParserTest, MaskUnitsAndInvalidValues) {
  ParseWarningSink warningSink;
  auto maybeDocument = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <defs>
        <mask id="valid" x="1" y="2" width="3" height="4" maskUnits="userSpaceOnUse"
              maskContentUnits="objectBoundingBox"/>
        <mask id="content-user" maskContentUnits="userSpaceOnUse"/>
        <mask id="invalid" maskUnits="bad" maskContentUnits="bad"/>
      </defs>
    </svg>
  )",
                                           warningSink);
  ASSERT_TRUE(maybeDocument.hasResult());
  auto document = std::move(maybeDocument).result();

  auto valid = QueryElement<SVGMaskElement>(document, "#valid");
  EXPECT_EQ(valid.x(), Lengthd(1));
  EXPECT_EQ(valid.y(), Lengthd(2));
  EXPECT_EQ(valid.width(), Lengthd(3));
  EXPECT_EQ(valid.height(), Lengthd(4));
  EXPECT_EQ(valid.maskUnits(), MaskUnits::UserSpaceOnUse);
  EXPECT_EQ(valid.maskContentUnits(), MaskContentUnits::ObjectBoundingBox);

  auto contentUser = QueryElement<SVGMaskElement>(document, "#content-user");
  EXPECT_EQ(contentUser.maskContentUnits(), MaskContentUnits::UserSpaceOnUse);

  auto invalid = QueryElement<SVGMaskElement>(document, "#invalid");
  EXPECT_EQ(invalid.maskUnits(), MaskUnits::ObjectBoundingBox);
  EXPECT_EQ(invalid.maskContentUnits(), MaskContentUnits::UserSpaceOnUse);
  EXPECT_THAT(warningSink.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("Invalid maskUnits value"))));
  EXPECT_THAT(warningSink.warnings(),
              testing::Contains(testing::Field(
                  &ParseDiagnostic::reason, testing::HasSubstr("Invalid maskContentUnits value"))));
}

// --- Pattern attributes ---

TEST(AttributeParserTest, PatternAttributes) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <pattern id="p" x="0" y="0" width="20" height="20"
                 patternUnits="userSpaceOnUse">
          <rect width="10" height="10" fill="red"/>
        </pattern>
      </defs>
    </svg>
  )");

  auto pattern = QueryElement<SVGPatternElement>(document, "#p");
  EXPECT_EQ(pattern.x(), Lengthd(0));
  EXPECT_EQ(pattern.y(), Lengthd(0));
  ASSERT_TRUE(pattern.width().has_value());
  EXPECT_EQ(pattern.width().value(), Lengthd(20));
  ASSERT_TRUE(pattern.height().has_value());
  EXPECT_EQ(pattern.height().value(), Lengthd(20));
  EXPECT_EQ(pattern.patternUnits(), PatternUnits::UserSpaceOnUse);
}

TEST(AttributeParserTest, PatternCommonAttributes) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <defs>
        <pattern id="base" width="10" height="10"/>
        <pattern id="p" width="20" height="20" viewBox="0 0 20 20"
                 preserveAspectRatio="xMaxYMin slice"
                 patternContentUnits="objectBoundingBox" href="#base"/>
      </defs>
    </svg>
  )");

  auto pattern = QueryElement<SVGPatternElement>(document, "#p");
  EXPECT_EQ(pattern.patternContentUnits(), PatternContentUnits::ObjectBoundingBox);
  EXPECT_EQ(pattern.preserveAspectRatio(),
            (PreserveAspectRatio{PreserveAspectRatio::Align::XMaxYMin,
                                 PreserveAspectRatio::MeetOrSlice::Slice}));
  ASSERT_TRUE(pattern.href().has_value());
  EXPECT_EQ(pattern.href().value(), "#base");
}

// --- Marker attributes ---

TEST(AttributeParserTest, MarkerAttributes) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <marker id="m" markerWidth="12" markerHeight="8" refX="6" refY="4">
          <path d="M0,0 L12,4 L0,8 Z"/>
        </marker>
      </defs>
    </svg>
  )");

  auto marker = QueryElement<SVGMarkerElement>(document, "#m");
  EXPECT_THAT(marker.markerWidth(), LengthIs(DoubleNear(12.0, 0.001), Lengthd::Unit::None));
  EXPECT_THAT(marker.markerHeight(), LengthIs(DoubleNear(8.0, 0.001), Lengthd::Unit::None));
  EXPECT_THAT(marker.refX(), LengthIs(DoubleNear(6.0, 0.001), Lengthd::Unit::None));
  EXPECT_THAT(marker.refY(), LengthIs(DoubleNear(4.0, 0.001), Lengthd::Unit::None));
}

TEST(AttributeParserTest, MarkerLengthAttributesWithUnits) {
  // markerWidth/markerHeight/refX/refY accept length units, including percentages (which resolve
  // against the referencing element's viewport at render time).
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 100">
      <defs>
        <marker id="m" markerWidth="10%" markerHeight="20%" refX="5%" refY="10px">
          <path d="M0,0 L12,4 L0,8 Z"/>
        </marker>
      </defs>
    </svg>
  )");

  auto marker = QueryElement<SVGMarkerElement>(document, "#m");
  EXPECT_THAT(marker.markerWidth(), LengthIs(DoubleNear(10.0, 0.001), Lengthd::Unit::Percent));
  EXPECT_THAT(marker.markerHeight(), LengthIs(DoubleNear(20.0, 0.001), Lengthd::Unit::Percent));
  EXPECT_THAT(marker.refX(), LengthIs(DoubleNear(5.0, 0.001), Lengthd::Unit::Percent));
  EXPECT_THAT(marker.refY(), LengthIs(DoubleNear(10.0, 0.001), Lengthd::Unit::Px));
}

TEST(AttributeParserTest, MarkerRefKeywords) {
  // SVG2: refX accepts left/center/right and refY accepts top/center/bottom, each
  // resolving to a percentage of the marker viewport (0%/50%/100%).
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <defs>
        <marker id="lt" refX="left" refY="top"><path d="M0,0Z"/></marker>
        <marker id="cc" refX="center" refY="center"><path d="M0,0Z"/></marker>
        <marker id="rb" refX="right" refY="bottom"><path d="M0,0Z"/></marker>
      </defs>
    </svg>
  )");

  auto lt = QueryElement<SVGMarkerElement>(document, "#lt");
  EXPECT_THAT(lt.refX(), LengthIs(DoubleNear(0.0, 0.001), Lengthd::Unit::Percent));
  EXPECT_THAT(lt.refY(), LengthIs(DoubleNear(0.0, 0.001), Lengthd::Unit::Percent));

  auto cc = QueryElement<SVGMarkerElement>(document, "#cc");
  EXPECT_THAT(cc.refX(), LengthIs(DoubleNear(50.0, 0.001), Lengthd::Unit::Percent));
  EXPECT_THAT(cc.refY(), LengthIs(DoubleNear(50.0, 0.001), Lengthd::Unit::Percent));

  auto rb = QueryElement<SVGMarkerElement>(document, "#rb");
  EXPECT_THAT(rb.refX(), LengthIs(DoubleNear(100.0, 0.001), Lengthd::Unit::Percent));
  EXPECT_THAT(rb.refY(), LengthIs(DoubleNear(100.0, 0.001), Lengthd::Unit::Percent));
}

TEST(AttributeParserTest, MarkerCommonAttributes) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <defs>
        <marker id="m" viewBox="0 0 12 8" preserveAspectRatio="xMinYMax meet"
                markerUnits="userSpaceOnUse" orient="auto-start-reverse">
          <path d="M0,0 L12,4 L0,8 Z"/>
        </marker>
      </defs>
    </svg>
  )");

  auto marker = QueryElement<SVGMarkerElement>(document, "#m");
  EXPECT_EQ(marker.markerUnits(), MarkerUnits::UserSpaceOnUse);
  EXPECT_EQ(marker.orient(), MarkerOrient::AutoStartReverse());
  EXPECT_EQ(marker.preserveAspectRatio(),
            (PreserveAspectRatio{PreserveAspectRatio::Align::XMinYMax,
                                 PreserveAspectRatio::MeetOrSlice::Meet}));
}

// --- viewBox attribute ---

// SVG 2 parses these attributes as CSS values, so white space around the value is allowed.
TEST(AttributeParserTest, SurroundingWhitespace) {
  ParseWarningSink warnings;
  auto maybeDocument = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox=" 0 0 10 20 "
         preserveAspectRatio=" none slice ">
      <linearGradient id="linear" x1=" 1 " x2=" 2px " gradientUnits=" userSpaceOnUse "
                      spreadMethod=" reflect "><stop id="stop" offset=" 50% "/></linearGradient>
      <pattern id="pattern" width=" 5 " patternUnits=" userSpaceOnUse "
               patternContentUnits=" objectBoundingBox "/>
      <clipPath id="clip" clipPathUnits=" objectBoundingBox "/>
      <mask id="mask" maskUnits=" userSpaceOnUse " maskContentUnits=" objectBoundingBox "/>
      <marker id="marker" refX=" center " refY=" 4 " markerWidth=" 6 " orient=" 90deg "
              markerUnits=" userSpaceOnUse "/>
      <marker id="auto" orient=" auto-start-reverse "/>
      <path id="path" d="M0 0H10" pathLength=" 30 "/>
      <text id="text" textLength=" 40 " lengthAdjust=" spacingAndGlyphs ">a</text>
      <text><textPath id="textPath" href="#path" method=" stretch " side=" right "
                      spacing=" auto " startOffset=" 5 ">b</textPath></text>
    </svg>)",
                                           warnings);
  ASSERT_THAT(maybeDocument, NoParseError());
  EXPECT_THAT(warnings.warnings(), testing::IsEmpty());
  SVGDocument document = std::move(maybeDocument).result();

  EXPECT_THAT(document.svgElement().viewBox(), testing::Optional(Box2d({0, 0}, {10, 20})));
  EXPECT_THAT(document.svgElement().getAttribute("viewBox"),
              testing::Optional(RcString(" 0 0 10 20 ")));
  EXPECT_THAT(document.svgElement().preserveAspectRatio(),
              testing::Eq(PreserveAspectRatio{PreserveAspectRatio::Align::None,
                                              PreserveAspectRatio::MeetOrSlice::Slice}));

  auto linear = QueryElement<SVGLinearGradientElement>(document, "#linear");
  EXPECT_THAT(linear.x1(), testing::Optional(Lengthd(1)));
  EXPECT_THAT(linear.x2(), testing::Optional(Lengthd(2, Lengthd::Unit::Px)));
  EXPECT_THAT(linear.gradientUnits(), testing::Eq(GradientUnits::UserSpaceOnUse));
  EXPECT_THAT(linear.spreadMethod(), testing::Eq(GradientSpreadMethod::Reflect));
  EXPECT_THAT(QueryElement<SVGStopElement>(document, "#stop").offset(), FloatNear(0.5f, 1e-6f));

  auto pattern = QueryElement<SVGPatternElement>(document, "#pattern");
  EXPECT_THAT(pattern.width(), testing::Optional(Lengthd(5)));
  EXPECT_THAT(pattern.patternUnits(), testing::Eq(PatternUnits::UserSpaceOnUse));
  EXPECT_THAT(pattern.patternContentUnits(), testing::Eq(PatternContentUnits::ObjectBoundingBox));
  EXPECT_THAT(QueryElement<SVGClipPathElement>(document, "#clip").clipPathUnits(),
              testing::Eq(ClipPathUnits::ObjectBoundingBox));
  auto mask = QueryElement<SVGMaskElement>(document, "#mask");
  EXPECT_THAT(mask.maskUnits(), testing::Eq(MaskUnits::UserSpaceOnUse));
  EXPECT_THAT(mask.maskContentUnits(), testing::Eq(MaskContentUnits::ObjectBoundingBox));

  auto marker = QueryElement<SVGMarkerElement>(document, "#marker");
  EXPECT_THAT(marker.refX(), testing::Eq(Lengthd(50, Lengthd::Unit::Percent)));
  EXPECT_THAT(marker.refY(), testing::Eq(Lengthd(4)));
  EXPECT_THAT(marker.markerWidth(), testing::Eq(Lengthd(6)));
  EXPECT_THAT(marker.markerUnits(), testing::Eq(MarkerUnits::UserSpaceOnUse));
  EXPECT_THAT(marker.orient(),
              testing::Eq(MarkerOrient::AngleRadians(MathConstants<double>::kHalfPi)));
  EXPECT_THAT(QueryElement<SVGMarkerElement>(document, "#auto").orient(),
              testing::Eq(MarkerOrient::AutoStartReverse()));

  EXPECT_THAT(QueryElement<SVGPathElement>(document, "#path").pathLength(),
              testing::Optional(30.0));
  auto text = QueryElement<SVGTextElement>(document, "#text");
  EXPECT_THAT(text.textLength(), testing::Optional(Lengthd(40)));
  EXPECT_THAT(text.lengthAdjust(), testing::Eq(LengthAdjust::SpacingAndGlyphs));
  const auto& textPath = QueryComponent<components::TextPathComponent>(document, "#textPath");
  EXPECT_THAT(textPath.method, testing::Eq(components::TextPathMethod::Stretch));
  EXPECT_THAT(textPath.side, testing::Eq(components::TextPathSide::Right));
  EXPECT_THAT(textPath.spacing, testing::Eq(components::TextPathSpacing::Auto));
  EXPECT_THAT(textPath.startOffset, testing::Optional(Lengthd(5)));
}

/// @test Attributes with a CSS grammar accept comments between their tokens.
TEST(AttributeParserTest, CssComments) {
  ParseWarningSink warnings;
  auto maybeDocument = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="/* a */0 0/**/10,/* , */20/**/"
         preserveAspectRatio="none/**/slice">
      <linearGradient id="linear" x1="/**/1" x2=" 2px /* ) */ " y2="calc(1px + 2px)/**/"
                      gradientUnits="/* a */ userSpaceOnUse/* b */"
                      spreadMethod="reflect/**/"><stop id="stop" offset="50%/**/"/></linearGradient>
      <pattern id="pattern" width="5/**/" patternUnits="userSpaceOnUse/**/"/>
      <marker id="marker" refX="center/**/" refY="/**/4" markerWidth="6/**/" orient="/**/90deg/**/"
              markerUnits="userSpaceOnUse/**/"/>
      <marker id="auto" orient="auto-start-reverse/**/"/>
      <path id="path" d="M0 0H10" pathLength="30/**/"/>
      <line id="line" x2="9/* open"/>
      <polygon id="polygon" points="0/**/0/* , */8,/**/0 8 8/**/"/>
      <polyline id="polyline" points="1 2/* 3 4"/>
      <text id="text" textLength="40/**/" lengthAdjust="spacingAndGlyphs/**/">a</text>
      <text><textPath id="textPath" href="#path" method="stretch/**/" side="right/**/"
                      spacing="auto/**/" startOffset="5/**/">b</textPath></text>
    </svg>)",
                                           warnings);
  ASSERT_THAT(maybeDocument, NoParseError());
  EXPECT_THAT(warnings.warnings(), testing::IsEmpty());
  SVGDocument document = std::move(maybeDocument).result();

  EXPECT_THAT(document.svgElement().viewBox(), testing::Optional(Box2d({0, 0}, {10, 20})));
  EXPECT_THAT(document.svgElement().preserveAspectRatio(),
              testing::Eq(PreserveAspectRatio{PreserveAspectRatio::Align::None,
                                              PreserveAspectRatio::MeetOrSlice::Slice}));

  auto linear = QueryElement<SVGLinearGradientElement>(document, "#linear");
  EXPECT_THAT(linear.x1(), testing::Optional(Lengthd(1)));
  EXPECT_THAT(linear.x2(), testing::Optional(Lengthd(2, Lengthd::Unit::Px)));
  EXPECT_THAT(linear.y2(), testing::Optional(Lengthd(3, Lengthd::Unit::Px)));
  EXPECT_THAT(linear.gradientUnits(), testing::Eq(GradientUnits::UserSpaceOnUse));
  EXPECT_THAT(linear.spreadMethod(), testing::Eq(GradientSpreadMethod::Reflect));
  EXPECT_THAT(QueryElement<SVGStopElement>(document, "#stop").offset(), FloatNear(0.5f, 1e-6f));

  auto pattern = QueryElement<SVGPatternElement>(document, "#pattern");
  EXPECT_THAT(pattern.width(), testing::Optional(Lengthd(5)));
  EXPECT_THAT(pattern.patternUnits(), testing::Eq(PatternUnits::UserSpaceOnUse));

  auto marker = QueryElement<SVGMarkerElement>(document, "#marker");
  EXPECT_THAT(marker.refX(), testing::Eq(Lengthd(50, Lengthd::Unit::Percent)));
  EXPECT_THAT(marker.refY(), testing::Eq(Lengthd(4)));
  EXPECT_THAT(marker.markerWidth(), testing::Eq(Lengthd(6)));
  EXPECT_THAT(marker.markerUnits(), testing::Eq(MarkerUnits::UserSpaceOnUse));
  EXPECT_THAT(marker.orient(),
              testing::Eq(MarkerOrient::AngleRadians(MathConstants<double>::kHalfPi)));
  EXPECT_THAT(QueryElement<SVGMarkerElement>(document, "#auto").orient(),
              testing::Eq(MarkerOrient::AutoStartReverse()));

  EXPECT_THAT(QueryElement<SVGPathElement>(document, "#path").pathLength(),
              testing::Optional(30.0));
  EXPECT_THAT(QueryElement<SVGLineElement>(document, "#line").x2(), testing::Eq(Lengthd(9)));
  EXPECT_THAT(QueryElement<SVGPolygonElement>(document, "#polygon").points(),
              testing::ElementsAre(Vector2d(0, 0), Vector2d(8, 0), Vector2d(8, 8)));
  EXPECT_THAT(QueryElement<SVGPolylineElement>(document, "#polyline").points(),
              testing::ElementsAre(Vector2d(1, 2)));

  auto text = QueryElement<SVGTextElement>(document, "#text");
  EXPECT_THAT(text.textLength(), testing::Optional(Lengthd(40)));
  EXPECT_THAT(text.lengthAdjust(), testing::Eq(LengthAdjust::SpacingAndGlyphs));
  const auto& textPath = QueryComponent<components::TextPathComponent>(document, "#textPath");
  EXPECT_THAT(textPath.method, testing::Eq(components::TextPathMethod::Stretch));
  EXPECT_THAT(textPath.side, testing::Eq(components::TextPathSide::Right));
  EXPECT_THAT(textPath.spacing, testing::Eq(components::TextPathSpacing::Auto));
  EXPECT_THAT(textPath.startOffset, testing::Optional(Lengthd(5)));
}

/// @test Attributes that hold numbers accept CSS math functions, in the markup and in an edit.
TEST(AttributeParserTest, MathFunctionsInNumberAttributes) {
  ParseWarningSink warnings;
  auto maybeDocument = SVGParser::ParseSVG(R"svg(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 calc(4 + 4) 9">
      <linearGradient><stop id="stop" offset="calc(20% + 30%)"/></linearGradient>
      <path id="path" d="M0 0H10" pathLength="calc(10 + 20)"/>
      <polygon id="polygon" points="0 0 calc(4 + 4) 0 8 8"/>
      <polyline id="polyline" points="1 calc(1 + 1)"/>
    </svg>)svg",
                                           warnings);
  ASSERT_THAT(maybeDocument, NoParseError());
  EXPECT_THAT(warnings.warnings(), testing::IsEmpty());
  SVGDocument document = std::move(maybeDocument).result();
  auto svg = document.svgElement();
  auto stop = QueryElement<SVGStopElement>(document, "#stop");
  auto path = QueryElement<SVGPathElement>(document, "#path");
  auto polygon = QueryElement<SVGPolygonElement>(document, "#polygon");

  EXPECT_THAT(svg.viewBox(), testing::Optional(Box2d({0, 0}, {8, 9})));
  EXPECT_THAT(stop.offset(), FloatNear(0.5f, 1e-6f));
  EXPECT_THAT(path.pathLength(), testing::Optional(30.0));
  EXPECT_THAT(polygon.points(),
              testing::ElementsAre(Vector2d(0, 0), Vector2d(8, 0), Vector2d(8, 8)));
  EXPECT_THAT(QueryElement<SVGPolylineElement>(document, "#polyline").points(),
              testing::ElementsAre(Vector2d(1, 2)));

  svg.setAttribute("viewBox", "0 0 calc(2 * 3) 7");
  stop.setAttribute("offset", "calc(1 / 4)");
  path.setAttribute("pathLength", "calc(10 - 20)");
  polygon.setAttribute("points", "calc(1) 2");

  EXPECT_THAT(svg.viewBox(), testing::Optional(Box2d({0, 0}, {6, 7})));
  EXPECT_THAT(stop.offset(), FloatNear(0.25f, 1e-6f));
  EXPECT_THAT(path.pathLength(), testing::Optional(0.0));
  EXPECT_THAT(polygon.points(), testing::ElementsAre(Vector2d(1, 2)));
}

/// @test Attributes with a CSS grammar accept escapes in keywords and units.
TEST(AttributeParserTest, CssEscapes) {
  ParseWarningSink warnings;
  auto maybeDocument = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" preserveAspectRatio="n\6f ne \73 lice">
      <linearGradient id="linear" gradientUnits="userSpace\4fnUse"/>
      <marker id="marker" refX="c\65nter" orient="\61uto"/>
      <line id="line" x2="9\px" y2="9\70 x/**/"/>
      <text><textPath id="textPath" href="#path" method="stretc\h">b</textPath></text>
    </svg>)",
                                           warnings);
  ASSERT_THAT(maybeDocument, NoParseError());
  EXPECT_THAT(warnings.warnings(), testing::IsEmpty());
  SVGDocument document = std::move(maybeDocument).result();

  EXPECT_THAT(document.svgElement().preserveAspectRatio(),
              testing::Eq(PreserveAspectRatio{PreserveAspectRatio::Align::None,
                                              PreserveAspectRatio::MeetOrSlice::Slice}));
  EXPECT_THAT(QueryElement<SVGLinearGradientElement>(document, "#linear").gradientUnits(),
              testing::Eq(GradientUnits::UserSpaceOnUse));
  auto marker = QueryElement<SVGMarkerElement>(document, "#marker");
  EXPECT_THAT(marker.refX(), testing::Eq(Lengthd(50, Lengthd::Unit::Percent)));
  EXPECT_THAT(marker.orient(), testing::Eq(MarkerOrient::Auto()));
  auto line = QueryElement<SVGLineElement>(document, "#line");
  EXPECT_THAT(line.x2(), testing::Eq(Lengthd(9, Lengthd::Unit::Px)));
  EXPECT_THAT(line.y2(), testing::Eq(Lengthd(9, Lengthd::Unit::Px)));
  EXPECT_THAT(QueryComponent<components::TextPathComponent>(document, "#textPath").method,
              testing::Eq(components::TextPathMethod::Stretch));
}

/// @test A comment ends a token, and an escaped digit is part of an identifier, not a number.
TEST(AttributeParserTest, CssCommentsDoNotJoinTokens) {
  ParseWarningSink warnings;
  auto maybeDocument = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 \38  8">
      <linearGradient id="linear" x1="10/**/px" x2="1/**/2" y1="/**/"
                      gradientUnits="userSpace/**/OnUse"/>
      <path id="path" d="M0 0H10" pathLength="3/**/0"/>
    </svg>)",
                                           warnings);
  ASSERT_THAT(maybeDocument, NoParseError());
  EXPECT_THAT(warnings.warnings(), testing::SizeIs(6));
  SVGDocument document = std::move(maybeDocument).result();

  EXPECT_THAT(document.svgElement().viewBox(), testing::Eq(std::nullopt));
  auto linear = QueryElement<SVGLinearGradientElement>(document, "#linear");
  EXPECT_THAT(linear.x1(), testing::Eq(std::nullopt));
  EXPECT_THAT(linear.x2(), testing::Eq(std::nullopt));
  EXPECT_THAT(linear.y1(), testing::Eq(std::nullopt));
  EXPECT_THAT(linear.gradientUnits(), testing::Eq(GradientUnits::ObjectBoundingBox));
  EXPECT_THAT(QueryElement<SVGPathElement>(document, "#path").pathLength(),
              testing::Eq(std::nullopt));
}

/// @test An edit reads the attribute as the parser does, and getAttribute() returns its text.
TEST(AttributeParserTest, CssTokensInAttributeEdits) {
  SVGDocument document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg"><linearGradient id="linear"/></svg>)");
  auto svg = document.svgElement();
  auto linear = QueryElement<SVGLinearGradientElement>(document, "#linear");

  svg.setAttribute("viewBox", "0 0/**/8 9");
  linear.setAttribute("x1", "/**/7px");
  linear.setAttribute("gradientUnits", "userSpace\\4fnUse/**/");

  EXPECT_THAT(svg.viewBox(), testing::Optional(Box2d({0, 0}, {8, 9})));
  EXPECT_THAT(linear.x1(), testing::Optional(Lengthd(7, Lengthd::Unit::Px)));
  EXPECT_THAT(linear.gradientUnits(), testing::Eq(GradientUnits::UserSpaceOnUse));
  EXPECT_THAT(svg.getAttribute("viewBox"), testing::Optional(ToStringIs("0 0/**/8 9")));
  EXPECT_THAT(linear.getAttribute("x1"), testing::Optional(ToStringIs("/**/7px")));
  EXPECT_THAT(linear.getAttribute("gradientUnits"),
              testing::Optional(ToStringIs("userSpace\\4fnUse/**/")));
}

/// @test Vertical tab is not CSS white space. XML text cannot hold one, so it only arrives in a
/// document that was built from nodes.
TEST(AttributeParserTest, SurroundingVerticalTabIsInvalid) {
  xml::XMLDocument tree;
  auto svg = xml::XMLNode::CreateElementNode(tree, "svg");
  svg.setAttribute("xmlns", "http://www.w3.org/2000/svg");
  svg.setAttribute("viewBox", "0 0 1 1\v");
  tree.root().appendChild(svg);
  auto gradient = xml::XMLNode::CreateElementNode(tree, "linearGradient");
  gradient.setAttribute("id", "linear");
  gradient.setAttribute("x1", "1\v");
  gradient.setAttribute("gradientUnits", "userSpaceOnUse\v");
  svg.appendChild(gradient);

  ParseWarningSink warnings;
  auto maybeDocument = SVGParser::ParseXMLDocument(std::move(tree), warnings);
  ASSERT_THAT(maybeDocument, NoParseError());
  SVGDocument document = std::move(maybeDocument).result();
  EXPECT_THAT(document.svgElement().viewBox(), testing::Eq(std::nullopt));
  auto linear = QueryElement<SVGLinearGradientElement>(document, "#linear");
  EXPECT_THAT(linear.x1(), testing::Eq(std::nullopt));
  EXPECT_THAT(linear.gradientUnits(), testing::Eq(GradientUnits::ObjectBoundingBox));
}

TEST(AttributeParserTest, SvgViewBox) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="10 20 300 400">
    </svg>
  )");

  auto svg = document.svgElement();
  auto viewBox = svg.viewBox();
  ASSERT_TRUE(viewBox.has_value());
  EXPECT_NEAR(viewBox->topLeft.x, 10.0, 0.001);
  EXPECT_NEAR(viewBox->topLeft.y, 20.0, 0.001);
  EXPECT_NEAR(viewBox->bottomRight.x, 310.0, 0.001);
  EXPECT_NEAR(viewBox->bottomRight.y, 420.0, 0.001);
}

// --- Length units ---

TEST(AttributeParserTest, LengthUnitPx) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect id="r" x="10px" y="0" width="50px" height="50"/>
    </svg>
  )");

  auto rect = QueryElement<SVGRectElement>(document, "#r");
  EXPECT_EQ(rect.x(), Lengthd(10, Lengthd::Unit::Px));
}

TEST(AttributeParserTest, LengthUnitEm) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect id="r" x="2em" y="0" width="50" height="50"/>
    </svg>
  )");

  auto rect = QueryElement<SVGRectElement>(document, "#r");
  EXPECT_EQ(rect.x(), Lengthd(2, Lengthd::Unit::Em));
}

TEST(AttributeParserTest, LengthUnitCm) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect id="r" x="3cm" y="0" width="50" height="50"/>
    </svg>
  )");

  auto rect = QueryElement<SVGRectElement>(document, "#r");
  EXPECT_EQ(rect.x(), Lengthd(3, Lengthd::Unit::Cm));
}

// --- Invalid attribute values ---

/// @test `auto` is only valid where the size is a CSS property, not in the other size attributes.
TEST(AttributeParserTest, AutoSizeIsInvalidOutsideTheSizeProperties) {
  for (const std::string_view element : {
           R"(<pattern width="auto"/>)",
           R"(<mask width="auto"/>)",
           R"(<marker markerWidth="auto"/>)",
       }) {
    SCOPED_TRACE(element);
    ParseWarningSink warnings;
    auto maybeDocument = SVGParser::ParseSVG(
        R"(<svg xmlns="http://www.w3.org/2000/svg">)" + std::string(element) + "</svg>", warnings);
    ASSERT_THAT(maybeDocument, NoParseError());
    EXPECT_THAT(warnings.warnings(), testing::SizeIs(1));
  }
}

TEST(AttributeParserTest, InvalidLengthIgnored) {
  ParseWarningSink warningSink;
  auto maybeResult = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect id="r" x="abc" y="0" width="50" height="50"/>
    </svg>
  )",
                                         warningSink);
  ASSERT_TRUE(maybeResult.hasResult());

  auto document = std::move(maybeResult).result();
  auto rect = QueryElement<SVGRectElement>(document, "#r");
  // Invalid value should be ignored, falling back to default (0).
  EXPECT_EQ(rect.x(), Lengthd(0));
}

TEST(AttributeParserTest, ExtraDataAfterLength) {
  ParseWarningSink warningSink;
  auto maybeResult = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect id="r" x="10xyz" y="0" width="50" height="50"/>
    </svg>
  )",
                                         warningSink);
  ASSERT_TRUE(maybeResult.hasResult());

  auto document = std::move(maybeResult).result();
  auto rect = QueryElement<SVGRectElement>(document, "#r");
  // Extra data after number should cause the value to be ignored.
  EXPECT_EQ(rect.x(), Lengthd(0));
}

// --- Generic attributes (id, class) ---

TEST(AttributeParserTest, IdAndClassAttributes) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect id="myRect" class="highlight" width="50" height="50"/>
    </svg>
  )");

  auto element = document.querySelector("#myRect");
  ASSERT_TRUE(element.has_value());
  EXPECT_EQ(element->id(), "myRect");
  EXPECT_EQ(element->className(), "highlight");
}

TEST(AttributeParserTest, ClassSelector) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <rect class="foo" width="50" height="50"/>
    </svg>
  )");

  auto element = document.querySelector(".foo");
  ASSERT_TRUE(element.has_value());
}

// --- Polygon and polyline ---

TEST(AttributeParserTest, PolygonPoints) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <polygon id="p" points="50,5 90,90 10,90"/>
    </svg>
  )");

  auto element = document.querySelector("#p");
  ASSERT_TRUE(element.has_value());
  // Polygon should be parseable without error.
}

TEST(AttributeParserTest, PolylinePoints) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <polyline id="p" points="10,10 50,50 90,10"/>
    </svg>
  )");

  auto element = document.querySelector("#p");
  ASSERT_TRUE(element.has_value());
}

// --- SVG root attributes ---

TEST(AttributeParserTest, SvgWidthHeight) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" width="400" height="300" viewBox="0 0 400 300">
    </svg>
  )");

  auto svg = document.svgElement();
  ASSERT_TRUE(svg.width().has_value());
  EXPECT_EQ(svg.width().value(), Lengthd(400));
  ASSERT_TRUE(svg.height().has_value());
  EXPECT_EQ(svg.height().value(), Lengthd(300));
}

// --- xlink:href backward compat ---

TEST(AttributeParserTest, XlinkHrefOnUse) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink"
         viewBox="0 0 100 100">
      <defs>
        <rect id="r" width="50" height="50"/>
      </defs>
      <use id="u" xlink:href="#r"/>
    </svg>
  )");

  auto use = QueryElement<SVGUseElement>(document, "#u");
  EXPECT_EQ(use.href(), "#r");
}

// --- Negative numbers ---

TEST(AttributeParserTest, NegativeCoordinates) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="-50 -50 200 200">
      <rect id="r" x="-10" y="-20" width="30" height="40"/>
    </svg>
  )");

  auto rect = QueryElement<SVGRectElement>(document, "#r");
  EXPECT_EQ(rect.x(), Lengthd(-10));
  EXPECT_EQ(rect.y(), Lengthd(-20));
}

// --- Floating point attributes ---

TEST(AttributeParserTest, FloatingPointValues) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
      <circle id="c" cx="12.5" cy="34.75" r="6.25"/>
    </svg>
  )");

  auto circle = QueryElement<SVGCircleElement>(document, "#c");
  EXPECT_EQ(circle.cx(), Lengthd(12.5));
  EXPECT_EQ(circle.cy(), Lengthd(34.75));
  EXPECT_EQ(circle.r(), Lengthd(6.25));
}

TEST(AttributeParserTest, InvalidPatternContentUnitsNamesAttribute) {
  ParseWarningSink warningSink;
  auto maybeDocument = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <pattern id="p" patternContentUnits="bad"/>
    </svg>
  )",
                                           warningSink);
  ASSERT_TRUE(maybeDocument.hasResult());
  EXPECT_THAT(warningSink.warnings(),
              testing::ElementsAre(
                  testing::Field(&ParseDiagnostic::reason,
                                 testing::HasSubstr("Invalid patternContentUnits value 'bad'"))));
}

TEST(AttributeParserTest, CommonInvalidAttributeBranchesWarnAndPreserveDefaults) {
  ParseWarningSink warningSink;
  SVGParser::Options options;
  options.disableUserAttributes = true;
  auto maybeDocument = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <defs>
        <linearGradient id="g" gradientUnits="bad" spreadMethod="bad"/>
        <clipPath id="clip" clipPathUnits="bad"/>
      </defs>
      <path id="path" d="M0,0 H10" pathLength="12px" custom-attr="removed"/>
      <rect id="rect" fill="not-a-color"/>
    </svg>
  )",
                                           warningSink, options);
  ASSERT_TRUE(maybeDocument.hasResult());
  auto document = std::move(maybeDocument).result();

  auto gradient = QueryElement<SVGLinearGradientElement>(document, "#g");
  EXPECT_EQ(gradient.gradientUnits(), GradientUnits::ObjectBoundingBox);
  EXPECT_EQ(gradient.spreadMethod(), GradientSpreadMethod::Pad);

  auto clip = QueryElement<SVGClipPathElement>(document, "#clip");
  EXPECT_EQ(clip.clipPathUnits(), ClipPathUnits::UserSpaceOnUse);

  auto path = document.querySelector("#path");
  ASSERT_TRUE(path.has_value());
  EXPECT_FALSE(path->getAttribute("custom-attr").has_value());

  EXPECT_THAT(warningSink.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("Invalid gradientUnits"))));
  EXPECT_THAT(warningSink.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("Invalid spreadMethod"))));
  EXPECT_THAT(warningSink.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("Invalid clipPathUnits"))));
  EXPECT_THAT(warningSink.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("Invalid pathLength value"))));
  EXPECT_THAT(warningSink.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("Unknown attribute"))));
}

TEST(AttributeParserTest, InvalidShapeGradientAndTextPathAttributesPreserveDefaults) {
  ParseWarningSink warningSink;
  auto maybeDocument = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <defs>
        <linearGradient id="linear" x1="bad" y1="bad" x2="bad" y2="bad"/>
        <radialGradient id="radial" cx="bad" cy="bad" r="bad" fx="bad" fy="bad" fr="bad"/>
      </defs>
      <line id="line" x1="bad" y1="bad" x2="bad" y2="bad"/>
      <text>
        <a id="link-spacing-glyphs" textLength="bad" lengthAdjust="spacingAndGlyphs">link</a>
      </text>
      <text>
        <tspan id="span-spacing" textLength="bad" lengthAdjust="spacing">span</tspan>
      </text>
      <text>
        <textPath id="bad-path-text" href="#path" startOffset="bad" method="bad" side="bad"
                  spacing="bad" x="bad" y="bad" dx="bad" dy="bad" rotate="bad">path</textPath>
      </text>
    </svg>
  )",
                                           warningSink);
  ASSERT_TRUE(maybeDocument.hasResult());
  auto document = std::move(maybeDocument).result();

  auto line = QueryElement<SVGLineElement>(document, "#line");
  EXPECT_EQ(line.x1(), Lengthd());
  EXPECT_EQ(line.y1(), Lengthd());
  EXPECT_EQ(line.x2(), Lengthd());
  EXPECT_EQ(line.y2(), Lengthd());

  auto linear = QueryElement<SVGLinearGradientElement>(document, "#linear");
  EXPECT_EQ(linear.x1(), std::nullopt);
  EXPECT_EQ(linear.y1(), std::nullopt);
  EXPECT_EQ(linear.x2(), std::nullopt);
  EXPECT_EQ(linear.y2(), std::nullopt);

  auto radial = QueryElement<SVGRadialGradientElement>(document, "#radial");
  EXPECT_EQ(radial.cx(), std::nullopt);
  EXPECT_EQ(radial.cy(), std::nullopt);
  EXPECT_EQ(radial.r(), std::nullopt);
  EXPECT_EQ(radial.fx(), std::nullopt);
  EXPECT_EQ(radial.fy(), std::nullopt);
  EXPECT_EQ(radial.fr(), std::nullopt);

  auto link = QueryElement<SVGAElement>(document, "#link-spacing-glyphs");
  EXPECT_EQ(link.textLength(), std::nullopt);
  EXPECT_EQ(link.lengthAdjust(), LengthAdjust::SpacingAndGlyphs);

  auto span = QueryElement<SVGTSpanElement>(document, "#span-spacing");
  EXPECT_EQ(span.textLength(), std::nullopt);
  EXPECT_EQ(span.lengthAdjust(), LengthAdjust::Spacing);

  auto pathText = QueryElement<SVGTextPathElement>(document, "#bad-path-text");
  EXPECT_EQ(pathText.startOffset(), std::nullopt);
  EXPECT_THAT(pathText.xList(), testing::IsEmpty());
  EXPECT_THAT(pathText.yList(), testing::IsEmpty());
  EXPECT_THAT(pathText.dxList(), testing::IsEmpty());
  EXPECT_THAT(pathText.dyList(), testing::IsEmpty());
  EXPECT_THAT(pathText.rotateList(), testing::IsEmpty());

  const auto& pathTextComponent =
      QueryComponent<components::TextPathComponent>(document, "#bad-path-text");
  EXPECT_EQ(pathTextComponent.method, components::TextPathMethod::Align);
  EXPECT_EQ(pathTextComponent.side, components::TextPathSide::Left);
  EXPECT_EQ(pathTextComponent.spacing, components::TextPathSpacing::Exact);
}

TEST(AttributeParserTest, TextAnchorAndPathAttributes) {
  ParseWarningSink warningSink;
  auto maybeDocument = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">
      <defs>
        <path id="path" d="M0,0 H100"/>
      </defs>
      <text id="text" x="1 2" y="3 4" dx="5 6" dy="7 8" rotate="10 20"
            textLength="30" lengthAdjust="spacing">Text</text>
      <text>
        <a id="link" xlink:href="#legacy" x="11 12" y="13 14" dx="15 16" dy="17 18"
           rotate="19 20" textLength="21" lengthAdjust="spacing">link</a>
      </text>
      <text>
        <textPath id="path-text" href="#path" startOffset="50%" method="align"
                  side="left" spacing="exact" x="22 23" y="24 25" dx="26 27" dy="28 29"
                  rotate="30 31" textLength="32" lengthAdjust="spacingAndGlyphs">path</textPath>
      </text>
      <text>
        <textPath id="path-text-variant" xlink:href="#path" method="stretch"
                  side="right" spacing="auto">variant</textPath>
      </text>
      <text id="invalid-text" lengthAdjust="bad" x="1,,2" y="3,,4" dx="5,,6"
            dy="7,,8" rotate="9deg extra">bad</text>
      <text>
        <a id="invalid-link" x="1,,2" y="3,,4" dx="5,,6" dy="7,,8"
           rotate="9deg extra" textLength="bad" lengthAdjust="spacingAndGlyphs">bad</a>
      </text>
      <text>
        <tspan id="invalid-tspan" x="1,,2" y="3,,4" dx="5,,6" dy="7,,8"
               rotate="9deg extra" textLength="bad" lengthAdjust="spacingAndGlyphs">bad</tspan>
      </text>
      <text>
        <textPath id="invalid-path-text" x="1,,2" y="3,,4" dx="5,,6" dy="7,,8"
                  rotate="9deg extra">bad</textPath>
      </text>
    </svg>
  )",
                                           warningSink);
  ASSERT_TRUE(maybeDocument.hasResult());
  auto document = std::move(maybeDocument).result();

  auto text = QueryElement<SVGTextElement>(document, "#text");
  EXPECT_THAT(text.xList(), testing::ElementsAre(Lengthd(1), Lengthd(2)));
  EXPECT_THAT(text.yList(), testing::ElementsAre(Lengthd(3), Lengthd(4)));
  EXPECT_THAT(text.dxList(), testing::ElementsAre(Lengthd(5), Lengthd(6)));
  EXPECT_THAT(text.dyList(), testing::ElementsAre(Lengthd(7), Lengthd(8)));
  EXPECT_THAT(text.rotateList(), testing::ElementsAre(10.0, 20.0));
  EXPECT_THAT(text.textLength(), testing::Optional(Lengthd(30)));
  EXPECT_EQ(text.lengthAdjust(), LengthAdjust::Spacing);

  auto link = QueryElement<SVGAElement>(document, "#link");
  EXPECT_THAT(link.href(), testing::Optional(RcString("#legacy")));
  EXPECT_THAT(link.xList(), testing::ElementsAre(Lengthd(11), Lengthd(12)));
  EXPECT_THAT(link.yList(), testing::ElementsAre(Lengthd(13), Lengthd(14)));
  EXPECT_THAT(link.dxList(), testing::ElementsAre(Lengthd(15), Lengthd(16)));
  EXPECT_THAT(link.dyList(), testing::ElementsAre(Lengthd(17), Lengthd(18)));
  EXPECT_THAT(link.rotateList(), testing::ElementsAre(19.0, 20.0));
  EXPECT_THAT(link.textLength(), testing::Optional(Lengthd(21)));
  EXPECT_EQ(link.lengthAdjust(), LengthAdjust::Spacing);

  auto pathText = QueryElement<SVGTextPathElement>(document, "#path-text");
  EXPECT_THAT(pathText.href(), testing::Optional(RcString("#path")));
  EXPECT_THAT(pathText.startOffset(), testing::Optional(Lengthd(50, Lengthd::Unit::Percent)));
  EXPECT_THAT(pathText.xList(), testing::ElementsAre(Lengthd(22), Lengthd(23)));
  EXPECT_THAT(pathText.yList(), testing::ElementsAre(Lengthd(24), Lengthd(25)));
  EXPECT_THAT(pathText.dxList(), testing::ElementsAre(Lengthd(26), Lengthd(27)));
  EXPECT_THAT(pathText.dyList(), testing::ElementsAre(Lengthd(28), Lengthd(29)));
  EXPECT_THAT(pathText.rotateList(),
              testing::ElementsAre(DoubleNear(30.0, 1e-12), DoubleNear(31.0, 1e-12)));
  EXPECT_THAT(pathText.textLength(), testing::Optional(Lengthd(32)));
  EXPECT_EQ(pathText.lengthAdjust(), LengthAdjust::SpacingAndGlyphs);
  const auto& pathTextComponent =
      QueryComponent<components::TextPathComponent>(document, "#path-text");
  EXPECT_EQ(pathTextComponent.method, components::TextPathMethod::Align);
  EXPECT_EQ(pathTextComponent.side, components::TextPathSide::Left);
  EXPECT_EQ(pathTextComponent.spacing, components::TextPathSpacing::Exact);

  const auto& pathTextVariant =
      QueryComponent<components::TextPathComponent>(document, "#path-text-variant");
  EXPECT_EQ(pathTextVariant.href, "#path");
  EXPECT_EQ(pathTextVariant.method, components::TextPathMethod::Stretch);
  EXPECT_EQ(pathTextVariant.side, components::TextPathSide::Right);
  EXPECT_EQ(pathTextVariant.spacing, components::TextPathSpacing::Auto);

  auto invalidText = QueryElement<SVGTextElement>(document, "#invalid-text");
  EXPECT_EQ(invalidText.lengthAdjust(), LengthAdjust::Spacing);
  auto invalidLink = QueryElement<SVGAElement>(document, "#invalid-link");
  EXPECT_EQ(invalidLink.lengthAdjust(), LengthAdjust::SpacingAndGlyphs);
  auto invalidTspan = QueryElement<SVGTSpanElement>(document, "#invalid-tspan");
  EXPECT_EQ(invalidTspan.lengthAdjust(), LengthAdjust::SpacingAndGlyphs);
  (void)QueryElement<SVGTextPathElement>(document, "#invalid-path-text");

  EXPECT_THAT(warningSink.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("Invalid lengthAdjust value"))));
  EXPECT_THAT(warningSink.warnings(),
              testing::Contains(
                  testing::Field(&ParseDiagnostic::reason, testing::HasSubstr("Invalid rotate"))));
}

TEST(AttributeParserTest, TextPathInlinePathAttribute) {
  ParseWarningSink warningSink;
  auto maybeDocument = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">
      <defs><path id="path" d="M0,0 H100"/></defs>
      <text><textPath id="inline-path" path="M 1 2 L 3 4">a</textPath></text>
      <text><textPath id="invalid-inline-path" path="q" xlink:href="#path">b</textPath></text>
      <text><textPath id="partial-inline-path" path="M 1 2 L 3 4 q">c</textPath></text>
    </svg>
  )",
                                           warningSink);
  ASSERT_TRUE(maybeDocument.hasResult());
  auto document = std::move(maybeDocument).result();

  const auto& inlinePath = QueryComponent<components::TextPathComponent>(document, "#inline-path");
  ASSERT_TRUE(inlinePath.inlinePath.has_value());
  EXPECT_THAT(inlinePath.inlinePath->points(),
              testing::ElementsAre(Vector2Near(1.0, 2.0), Vector2Near(3.0, 4.0)));

  // An unparsable `path` stores no geometry, so `href` still supplies the path.
  const auto& invalidInlinePath =
      QueryComponent<components::TextPathComponent>(document, "#invalid-inline-path");
  EXPECT_THAT(invalidInlinePath.inlinePath, testing::Eq(std::nullopt));
  EXPECT_EQ(invalidInlinePath.href, "#path");

  // Path data is kept up to but not including the command holding the first error, per SVG 2
  // error handling, so a partially valid value still stores its prefix.
  const auto& partialInlinePath =
      QueryComponent<components::TextPathComponent>(document, "#partial-inline-path");
  ASSERT_TRUE(partialInlinePath.inlinePath.has_value());
  EXPECT_THAT(partialInlinePath.inlinePath->points(),
              testing::ElementsAre(Vector2Near(1.0, 2.0), Vector2Near(3.0, 4.0)));
}

// --- Length parsing edge cases ---

TEST(AttributeParserTest, LengthTrailingDataWarnsAndKeepsDefault) {
  ParseWarningSink warningSink;
  auto maybeDocument = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <line id="line" x1="1 2"/>
      <mask id="mask" x="bad" y="bad" width="bad" height="bad"/>
    </svg>
  )",
                                           warningSink);
  ASSERT_TRUE(maybeDocument.hasResult());
  auto document = std::move(maybeDocument).result();

  // Trailing data invalidates the whole attribute, keeping the default value.
  auto line = QueryElement<SVGLineElement>(document, "#line");
  EXPECT_EQ(line.x1(), Lengthd());

  // Invalid mask geometry values keep the auto (nullopt) defaults.
  auto mask = QueryElement<SVGMaskElement>(document, "#mask");
  EXPECT_EQ(mask.x(), std::nullopt);
  EXPECT_EQ(mask.y(), std::nullopt);
  EXPECT_EQ(mask.width(), std::nullopt);
  EXPECT_EQ(mask.height(), std::nullopt);

  EXPECT_THAT(
      warningSink.warnings(),
      testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                       testing::HasSubstr("Unexpected data at end of attribute"))));
}

TEST(AttributeParserTest, MarkerOrientTrailingDataAndInvalidLengths) {
  ParseWarningSink warningSink;
  auto maybeDocument = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <defs>
        <marker id="m" orient="45 extra" markerHeight="bad" refX="bad" refY="bad"/>
      </defs>
    </svg>
  )",
                                           warningSink);
  ASSERT_TRUE(maybeDocument.hasResult());
  auto document = std::move(maybeDocument).result();

  auto marker = QueryElement<SVGMarkerElement>(document, "#m");

  // The angle before the extra data is still applied, with a warning.
  EXPECT_EQ(marker.orient().type(), MarkerOrient::Type::Angle);
  EXPECT_NEAR(marker.orient().computeAngleRadians(Vector2d(1.0, 0.0)),
              45.0 * MathConstants<double>::kDegToRad, 1e-9);

  // Invalid lengths keep the SVG defaults: markerHeight=3, refX=0, refY=0.
  EXPECT_THAT(marker.markerHeight(), LengthIs(DoubleNear(3.0, 0.001), Lengthd::Unit::None));
  EXPECT_THAT(marker.refX(), LengthIs(DoubleNear(0.0, 0.001), Lengthd::Unit::None));
  EXPECT_THAT(marker.refY(), LengthIs(DoubleNear(0.0, 0.001), Lengthd::Unit::None));

  EXPECT_THAT(
      warningSink.warnings(),
      testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                       testing::HasSubstr("Unexpected data after angle value"))));
}

TEST(AttributeParserTest, ImageInvalidPreserveAspectRatioKeepsDefault) {
  ParseWarningSink warningSink;
  auto maybeDocument = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <image id="img" width="10" height="10" href="test.png" preserveAspectRatio="bad"/>
    </svg>
  )",
                                           warningSink);
  ASSERT_TRUE(maybeDocument.hasResult());
  auto document = std::move(maybeDocument).result();

  auto image = QueryElement<SVGImageElement>(document, "#img");
  EXPECT_EQ(image.preserveAspectRatio(), PreserveAspectRatio());

  EXPECT_THAT(warningSink.warnings(), testing::Contains(testing::Field(
                                          &ParseDiagnostic::reason, testing::HasSubstr("align"))));
}

// --- Filter enum and separator edge cases ---

// --- Animation attribute edge cases ---

TEST(AttributeParserTest, AnimateValueListEdgeCases) {
  auto document = ParseSVGExperimental(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <rect width="10" height="10">
        <animate id="a1" attributeName="fill" values="red ;; blue " calcMode="linear"/>
        <animate id="a2" attributeName="width" keyTimes="0;0.25 0.5;1"/>
        <animate id="a3" attributeName="width" keyTimes="0;bad;1"/>
      </rect>
    </svg>
  )");

  // Surrounding whitespace is trimmed, and only an empty last item is removed:
  // https://w3c.github.io/svgwg/specs/animations/#ValuesAttribute
  const auto& a1 = QueryComponent<components::AnimateValueComponent>(document, "#a1");
  EXPECT_THAT(a1.values, testing::ElementsAre("red", "", "blue"));
  EXPECT_EQ(a1.calcMode, components::CalcMode::Linear);

  // A semicolon group may contain multiple whitespace-separated numbers.
  const auto& a2 = QueryComponent<components::AnimateValueComponent>(document, "#a2");
  EXPECT_THAT(a2.keyTimes, testing::ElementsAre(0.0, 0.25, 0.5, 1.0));

  // A malformed entry rejects the entire key-time list.
  const auto& a3 = QueryComponent<components::AnimateValueComponent>(document, "#a3");
  EXPECT_THAT(a3.keyTimes, testing::IsEmpty());
  EXPECT_EQ(a3.valid, false);
}

TEST(AttributeParserTest, AnimationTimingAttributeEdgeCases) {
  SVGParser::Options options;
  options.enableExperimental = true;
  options.disableUserAttributes = false;

  ParseWarningSink warningSink;
  auto maybeDocument = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <rect width="10" height="10">
        <animate id="a1" attributeName="width" begin="5s; 2s; 10s" end="indefinite"
                 fill="remove" repeatCount="indefinite" restart="always" min="1s" max="4s"
                 data-user="kept"/>
        <animate id="a2" attributeName="width" dur="bad" repeatCount="bad" repeatDur="bad"
                 min="bad" max="bad"/>
        <animate id="a3" attributeName="width" dur="0s"/>
        <animate id="a4" attributeName="width" dur="-1s"/>
      </rect>
    </svg>
  )",
                                           warningSink, options);
  ASSERT_TRUE(maybeDocument.hasResult());
  auto document = std::move(maybeDocument).result();

  const auto& t1 = QueryComponent<components::AnimationTimingComponent>(document, "#a1");
  // The earliest offset in the begin list wins.
  ASSERT_TRUE(t1.beginOffset.has_value());
  EXPECT_DOUBLE_EQ(t1.beginOffset->seconds(), 2.0);
  // "indefinite" is recorded but produces no end offset.
  EXPECT_EQ(t1.endValue, "indefinite");
  EXPECT_EQ(t1.endOffset, std::nullopt);
  EXPECT_EQ(t1.fill, components::AnimationFill::Remove);
  ASSERT_TRUE(t1.repeatCount.has_value());
  EXPECT_EQ(*t1.repeatCount, std::numeric_limits<double>::infinity());
  EXPECT_EQ(t1.restart, components::AnimationRestart::Always);
  ASSERT_TRUE(t1.min.has_value());
  EXPECT_DOUBLE_EQ(t1.min->seconds(), 1.0);
  ASSERT_TRUE(t1.max.has_value());
  EXPECT_DOUBLE_EQ(t1.max->seconds(), 4.0);

  // Attributes not handled by the animation specialization fall through to the common path.
  auto animate1 = document.querySelector("#a1");
  ASSERT_TRUE(animate1.has_value());
  EXPECT_THAT(animate1->getAttribute("data-user"), testing::Optional(RcString("kept")));

  // Invalid clock and number values leave the timing defaults untouched.
  const auto& t2 = QueryComponent<components::AnimationTimingComponent>(document, "#a2");
  EXPECT_EQ(t2.dur, std::nullopt);
  EXPECT_EQ(t2.repeatCount, std::nullopt);
  EXPECT_EQ(t2.repeatDur, std::nullopt);
  EXPECT_EQ(t2.min, std::nullopt);
  EXPECT_EQ(t2.max, std::nullopt);

  // Non-positive dur values are ignored so the simple duration remains indefinite.
  const auto& t3 = QueryComponent<components::AnimationTimingComponent>(document, "#a3");
  EXPECT_EQ(t3.dur, std::nullopt);
  const auto& t4 = QueryComponent<components::AnimationTimingComponent>(document, "#a4");
  EXPECT_EQ(t4.dur, std::nullopt);
}

TEST(AttributeParserTest, AnimateTransformSkewYHrefAndSetAttributes) {
  SVGParser::Options options;
  options.enableExperimental = true;
  options.disableUserAttributes = false;

  ParseWarningSink warningSink;
  auto maybeDocument = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <rect id="r" width="10" height="10"/>
      <animateTransform id="at" attributeName="transform" type="skewY" href="#r"
                        from="0" to="45"/>
      <set id="st" attributeName="width" to="20" href="#r" data-user="kept"/>
    </svg>
  )",
                                           warningSink, options);
  ASSERT_TRUE(maybeDocument.hasResult());
  auto document = std::move(maybeDocument).result();

  const auto& transformComp =
      QueryComponent<components::AnimateTransformComponent>(document, "#at");
  EXPECT_EQ(transformComp.type, components::TransformAnimationType::SkewY);
  EXPECT_EQ(transformComp.href, "#r");

  const auto& setComp = QueryComponent<components::SetAnimationComponent>(document, "#st");
  EXPECT_EQ(setComp.href, "#r");

  // Attributes not handled by the set specialization fall through to the common path.
  auto set = document.querySelector("#st");
  ASSERT_TRUE(set.has_value());
  EXPECT_THAT(set->getAttribute("data-user"), testing::Optional(RcString("kept")));
}

// --- Text positioning list errors ---

TEST(AttributeParserTest, InvalidPositioningListsWarnAndAreEmpty) {
  ParseWarningSink warningSink;
  auto maybeDocument = SVGParser::ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg">
      <text id="text" rotate="45,">one</text>
      <text>
        <a id="link" rotate="45," lengthAdjust="bad" x="1 bad" y="2 bad" dx="3 bad"
           dy="4 bad">two</a>
      </text>
      <text>
        <tspan id="span" rotate="45," lengthAdjust="bad">three</tspan>
      </text>
      <text>
        <textPath id="path-text" rotate="45,">four</textPath>
      </text>
    </svg>
  )",
                                           warningSink);
  ASSERT_TRUE(maybeDocument.hasResult());
  auto document = std::move(maybeDocument).result();

  // One error makes the whole list invalid; it is reported as a warning.
  EXPECT_THAT(QueryElement<SVGTextElement>(document, "#text").rotateList(), testing::IsEmpty());

  auto link = QueryElement<SVGAElement>(document, "#link");
  EXPECT_THAT(link.rotateList(), testing::IsEmpty());
  // Invalid lengthAdjust on <a> keeps the default.
  EXPECT_EQ(link.lengthAdjust(), LengthAdjust::Spacing);
  EXPECT_THAT(link.xList(), testing::IsEmpty());
  EXPECT_THAT(link.yList(), testing::IsEmpty());
  EXPECT_THAT(link.dxList(), testing::IsEmpty());
  EXPECT_THAT(link.dyList(), testing::IsEmpty());

  auto span = QueryElement<SVGTSpanElement>(document, "#span");
  EXPECT_THAT(span.rotateList(), testing::IsEmpty());
  EXPECT_EQ(span.lengthAdjust(), LengthAdjust::Spacing);

  EXPECT_THAT(QueryElement<SVGTextPathElement>(document, "#path-text").rotateList(),
              testing::IsEmpty());

  EXPECT_THAT(warningSink.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("Unexpected trailing comma")))
                  .Times(4));
}

TEST(AttributeParserTest, AElementHrefPrecedesXLinkHrefInBothOrders) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">
      <a id="href-first" href="https://example.test/href" xlink:href="https://example.test/xlink"/>
      <a id="xlink-first" xlink:href="https://example.test/xlink" href="https://example.test/href"/>
      <a id="xlink-only" xlink:href="https://example.test/xlink"/>
      <a id="empty-href" href="" xlink:href="https://example.test/xlink"/>
    </svg>
  )");

  EXPECT_EQ(QueryElement<SVGAElement>(document, "#href-first").href(), "https://example.test/href");
  EXPECT_EQ(QueryElement<SVGAElement>(document, "#xlink-first").href(),
            "https://example.test/href");
  EXPECT_EQ(QueryElement<SVGAElement>(document, "#xlink-only").href(),
            "https://example.test/xlink");
  EXPECT_EQ(QueryElement<SVGAElement>(document, "#empty-href").href(), std::nullopt);
}

TEST(AttributeParserTest, ImageElementHrefPrecedesXLinkHrefInBothOrders) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">
      <image id="href-first" href="href.png" xlink:href="xlink.png"/>
      <image id="xlink-first" xlink:href="xlink.png" href="href.png"/>
      <image id="xlink-only" xlink:href="xlink.png"/>
      <image id="empty-href" href="" xlink:href="xlink.png"/>
    </svg>
  )");

  EXPECT_EQ(QueryElement<SVGImageElement>(document, "#href-first").href(), "href.png");
  EXPECT_EQ(QueryElement<SVGImageElement>(document, "#xlink-first").href(), "href.png");
  EXPECT_EQ(QueryElement<SVGImageElement>(document, "#xlink-only").href(), "xlink.png");
  EXPECT_EQ(QueryElement<SVGImageElement>(document, "#empty-href").href(), "");
}

TEST(AttributeParserTest, TextPathElementHrefPrecedesXLinkHrefInBothOrders) {
  auto document = ParseSVG(R"(
    <svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">
      <defs>
        <path id="href-path" d="M 0 0 L 10 0"/>
        <path id="xlink-path" d="M 0 10 L 10 10"/>
      </defs>
      <text>
        <textPath id="href-first" href="#href-path" xlink:href="#xlink-path">a</textPath>
        <textPath id="xlink-first" xlink:href="#xlink-path" href="#href-path">b</textPath>
        <textPath id="xlink-only" xlink:href="#xlink-path">c</textPath>
        <textPath id="empty-href" href="" xlink:href="#xlink-path">d</textPath>
      </text>
    </svg>
  )");

  EXPECT_EQ(QueryElement<SVGTextPathElement>(document, "#href-first").href(), "#href-path");
  EXPECT_EQ(QueryElement<SVGTextPathElement>(document, "#xlink-first").href(), "#href-path");
  EXPECT_EQ(QueryElement<SVGTextPathElement>(document, "#xlink-only").href(), "#xlink-path");
  EXPECT_EQ(QueryElement<SVGTextPathElement>(document, "#empty-href").href(), std::nullopt);
}

}  // namespace donner::svg::parser
