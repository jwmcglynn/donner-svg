#include "donner/svg/parser/SvgViewSpecParser.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>
#include <ostream>

#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"

namespace donner::svg {

void PrintTo(const SvgViewSpec& spec, std::ostream* os) {
  *os << "SvgViewSpec{viewBox=" << testing::PrintToString(spec.viewBox)
      << ", preserveAspectRatio=" << testing::PrintToString(spec.preserveAspectRatio)
      << ", unzoomedCanvasFromRoot=" << testing::PrintToString(spec.unzoomedCanvasFromRoot) << "}";
}

}  // namespace donner::svg

namespace donner::svg::parser {
namespace {

using Align = PreserveAspectRatio::Align;
using MeetOrSlice = PreserveAspectRatio::MeetOrSlice;
using testing::AllOf;
using testing::Eq;
using testing::Field;
using testing::HasSubstr;
using testing::Optional;

TEST(SvgViewSpecParserTest, ViewBoxOnly) {
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(viewBox(0,0,16,32))"),
              ParseResultIs(AllOf(Field(&SvgViewSpec::viewBox, Optional(Box2d({0, 0}, {16, 32}))),
                                  Field(&SvgViewSpec::preserveAspectRatio, Eq(std::nullopt)),
                                  Field(&SvgViewSpec::unzoomedCanvasFromRoot, Eq(std::nullopt)))));
}

TEST(SvgViewSpecParserTest, ViewBoxWithSpacesAndCalc) {
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(viewBox(10 20 30 40))"),
              ParseResultIs(Field(&SvgViewSpec::viewBox, Optional(Box2d({10, 20}, {40, 60})))));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(viewBox(calc(2 + 3), 0, 16, 8))"),
              ParseResultIs(Field(&SvgViewSpec::viewBox, Optional(Box2d({5, 0}, {21, 8})))));
}

TEST(SvgViewSpecParserTest, ZeroSizeViewBoxIsAccepted) {
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(viewBox(0,0,0,16))"),
              ParseResultIs(Field(&SvgViewSpec::viewBox, Optional(Box2d({0, 0}, {0, 16})))));
}

TEST(SvgViewSpecParserTest, PreserveAspectRatioOnly) {
  EXPECT_THAT(
      SvgViewSpecParser::Parse("svgView(preserveAspectRatio(none))"),
      ParseResultIs(AllOf(Field(&SvgViewSpec::viewBox, Eq(std::nullopt)),
                          Field(&SvgViewSpec::preserveAspectRatio,
                                Optional(PreserveAspectRatio{Align::None, MeetOrSlice::Meet})),
                          Field(&SvgViewSpec::unzoomedCanvasFromRoot, Eq(std::nullopt)))));
  EXPECT_THAT(
      SvgViewSpecParser::Parse("svgView(preserveAspectRatio(xMinYMax slice))"),
      ParseResultIs(Field(&SvgViewSpec::preserveAspectRatio,
                          Optional(PreserveAspectRatio{Align::XMinYMax, MeetOrSlice::Slice}))));
}

TEST(SvgViewSpecParserTest, TransformOnly) {
  const ParseResult<SvgViewSpec> parsed =
      SvgViewSpecParser::Parse("svgView(transform(translate(10, 20) scale(2)))");
  ASSERT_THAT(parsed, NoParseError());
  ASSERT_THAT(parsed.result().unzoomedCanvasFromRoot.has_value(), Eq(true));
  EXPECT_THAT(*parsed.result().unzoomedCanvasFromRoot,
              TransformEq(Transform2d::Scale(2.0) * Transform2d::Translate(10.0, 20.0)));
  EXPECT_THAT(parsed.result().viewBox, Eq(std::nullopt));
  EXPECT_THAT(parsed.result().preserveAspectRatio, Eq(std::nullopt));
}

TEST(SvgViewSpecParserTest, MultipleParametersCombined) {
  const ParseResult<SvgViewSpec> parsed = SvgViewSpecParser::Parse(
      "svgView(viewBox(16,0,8,16);preserveAspectRatio(xMaxYMin slice);transform(translate(4,2)))");
  ASSERT_THAT(parsed, NoParseError());
  EXPECT_THAT(parsed.result().viewBox, Optional(Box2d({16, 0}, {24, 16})));
  EXPECT_THAT(parsed.result().preserveAspectRatio,
              Optional(PreserveAspectRatio{Align::XMaxYMin, MeetOrSlice::Slice}));
  ASSERT_THAT(parsed.result().unzoomedCanvasFromRoot.has_value(), Eq(true));
  EXPECT_THAT(*parsed.result().unzoomedCanvasFromRoot,
              TransformEq(Transform2d::Translate(4.0, 2.0)));
}

TEST(SvgViewSpecParserTest, RejectsInvalidWrapperAndEmptySpec) {
  EXPECT_THAT(SvgViewSpecParser::Parse(""), ParseErrorIs("Expected svgView(...) specification"));
  EXPECT_THAT(SvgViewSpecParser::Parse("viewBox(0,0,10,10)"),
              ParseErrorIs("Expected svgView(...) specification"));
  EXPECT_THAT(SvgViewSpecParser::Parse("SVGVIEW(viewBox(0,0,10,10))"),
              ParseErrorIs("Expected svgView(...) specification"));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(viewBox(0,0,10,10)"),
              ParseErrorIs("Unclosed '(' in svgView()"));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(viewBox(0,0,10,10"),
              ParseErrorIs("Expected svgView(...) specification"));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(viewBox(0,0,10,10))extra"),
              ParseErrorIs("Expected svgView(...) specification"));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView()"), ParseErrorIs("Empty svgView() specification"));
}

TEST(SvgViewSpecParserTest, RejectsUnbalancedParensAndEmptySegments) {
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(viewBox(0,0,10,10)))"),
              ParseErrorIs("Unexpected ')' in svgView()"));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(viewBox(0,0,10,10;preserveAspectRatio(none))"),
              ParseErrorIs("Unclosed '(' in svgView()"));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(;viewBox(0,0,10,10))"),
              ParseErrorIs("Empty parameter in svgView()"));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(viewBox(0,0,10,10);)"),
              ParseErrorIs("Empty parameter in svgView()"));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(viewBox(0,0,10,10);;preserveAspectRatio(none))"),
              ParseErrorIs("Empty parameter in svgView()"));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(viewBox(0,0,10,10)extra(1))"),
              ParseErrorIs("Unexpected trailing content after parameter in svgView()"));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(viewBox)"),
              ParseErrorIs("Expected name(value) parameter in svgView()"));
}

TEST(SvgViewSpecParserTest, RejectsUnsupportedAndDuplicateParameters) {
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(unknown(1))"),
              ParseErrorIs("Unsupported svgView() parameter: 'unknown'"));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(zoomAndPan(disable))"),
              ParseErrorIs("Unsupported svgView() parameter: 'zoomAndPan'"));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(viewTarget(rect1))"),
              ParseErrorIs("Unsupported svgView() parameter: 'viewTarget'"));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(viewBox(0,0,10,10);viewBox(0,0,20,20))"),
              ParseErrorIs("Duplicate viewBox parameter in svgView()"));
  EXPECT_THAT(
      SvgViewSpecParser::Parse("svgView(preserveAspectRatio(none);preserveAspectRatio(none))"),
      ParseErrorIs("Duplicate preserveAspectRatio parameter in svgView()"));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(transform(scale(2));transform(scale(3)))"),
              ParseErrorIs("Duplicate transform parameter in svgView()"));
}

TEST(SvgViewSpecParserTest, RejectsInvalidParameterValuesAndRebasesRanges) {
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(viewBox(0,0,-10,10))"),
              ParseErrorIs("Width and height should be positive"));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(viewBox(0,0,10))"),
              AllOf(ParseErrorIs("Failed to parse number: Unexpected end of string"),
                    ParseErrorRange(22, 22)));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(preserveAspectRatio(bad))"),
              AllOf(ParseErrorIs("Invalid align: 'bad'"), ParseErrorRange(28, 31)));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(transform())"),
              ParseErrorIs("Empty transform parameter in svgView()"));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(transform( ))"),
              ParseErrorIs("Empty transform parameter in svgView()"));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(transform(scale(1e200) scale(1e200)))"),
              ParseErrorIs("Transform out of range"));
  EXPECT_THAT(SvgViewSpecParser::Parse("svgView(transform(bogus(1)))"),
              ParseErrorIs("Unexpected function 'bogus'"));
}

}  // namespace
}  // namespace donner::svg::parser
