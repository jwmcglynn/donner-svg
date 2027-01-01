#include "donner/css/parser/ValueParser.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <limits>
#include <optional>
#include <string>
#include <string_view>

#include "donner/css/parser/tests/TokenTestUtils.h"

using testing::ElementsAre;
using testing::Eq;
using testing::Optional;

namespace donner::css::parser {

TEST(ValueParser, Empty) {
  EXPECT_THAT(ValueParser::Parse(""), ElementsAre());
  EXPECT_THAT(ValueParser::Parse(" \t\f"), ElementsAre());
}

TEST(ValueParser, Basic) {
  EXPECT_THAT(ValueParser::Parse("test"), ElementsAre(TokenIsIdent("test")));
  EXPECT_THAT(ValueParser::Parse(" test \t"), ElementsAre(TokenIsIdent("test")));

  EXPECT_THAT(ValueParser::Parse("rgb(0,1,2)"),
              ElementsAre(FunctionIs(
                  "rgb", ElementsAre(TokenIsNumber(0, "0", NumberType::Integer), TokenIsComma(),
                                     TokenIsNumber(1, "1", NumberType::Integer), TokenIsComma(),
                                     TokenIsNumber(2, "2", NumberType::Integer)))));
  EXPECT_THAT(ValueParser::Parse("one two"),
              ElementsAre(TokenIsIdent("one"), TokenIsWhitespace(" "), TokenIsIdent("two")));
}

TEST(ValueParser, ParseWithinLimits) {
  for (const std::string_view text :
       {"", " ", " a  b ", "rgb(0, 1, 2", "a /* b */ c /*", "{a;b} !"}) {
    EXPECT_THAT(ValueParser::ParseWithinLimits(text),
                Optional(testing::ElementsAreArray(ValueParser::Parse(text))))
        << text;
  }
}

TEST(ValueParser, ParseWithinLimitsRejectsALargeValue) {
  const auto nested = [](std::size_t depth) {
    return std::string(depth, '(') + "a" + std::string(depth, ')');
  };
  EXPECT_THAT(ValueParser::ParseWithinLimits(nested(64)), Optional(testing::SizeIs(1)));
  EXPECT_THAT(ValueParser::ParseWithinLimits(nested(65)), Eq(std::nullopt));
  EXPECT_THAT(ValueParser::ParseWithinLimits(std::string(16 * 1024, '+')),
              Optional(testing::SizeIs(16 * 1024)));
  EXPECT_THAT(ValueParser::ParseWithinLimits(std::string(16 * 1024 + 1, '+')), Eq(std::nullopt));
}

TEST(ValueParser, ParseResolution) {
  const auto parse = [](std::string_view str) {
    const std::vector<ComponentValue> values = ValueParser::Parse(str);
    return values.size() == 1 ? ValueParser::ParseResolution(values.front()) : std::nullopt;
  };
  EXPECT_THAT(parse("2x"), Optional(2.0));
  EXPECT_THAT(parse("1.5DPPX"), Optional(1.5));
  EXPECT_THAT(parse("144dpi"), Optional(1.5));
  EXPECT_THAT(parse("96dpcm"), Optional(testing::DoubleEq(2.54)));
  EXPECT_THAT(parse("1e999dpcm"), Optional(std::numeric_limits<double>::max()));
  EXPECT_THAT(parse("-1e999dpcm"), Optional(std::numeric_limits<double>::lowest()));
  EXPECT_THAT(parse("-1x"), Optional(-1.0));

  for (const char* invalid : {"2", "2px", "2%", "x", "infinite", "'2x'", "calc(2x)"}) {
    EXPECT_THAT(parse(invalid), testing::Eq(std::nullopt)) << invalid;
  }
}

TEST(ValueParser, ImportantNotSupported) {
  EXPECT_THAT(ValueParser::Parse("test !important"),
              ElementsAre(TokenIsIdent("test"), TokenIsWhitespace(" "), TokenIsDelim('!'),
                          TokenIsIdent("important")))
      << "!important should not be considered special here";
}

TEST(ValueParser, SupportsComments) {
  EXPECT_THAT(ValueParser::Parse("/*comment*/red"), ElementsAre(TokenIsIdent("red")));
}

/// The end of the input closes a comment and every function and block around it, and leaves no
/// value.
TEST(ValueParser, EndOfInputClosesComments) {
  EXPECT_THAT(ValueParser::Parse("/* x"), ElementsAre());
  EXPECT_THAT(ValueParser::Parse("red /* x"), ElementsAre(TokenIsIdent("red")));
  EXPECT_THAT(ValueParser::Parse("f(red/* x"),
              ElementsAre(FunctionIs("f", ElementsAre(TokenIsIdent("red")))));
  EXPECT_THAT(ValueParser::Parse("f(red/* x */"),
              ElementsAre(FunctionIs("f", ElementsAre(TokenIsIdent("red")))));
  EXPECT_THAT(ValueParser::Parse("[red/* x"),
              ElementsAre(SimpleBlockIsSquare(ElementsAre(TokenIsIdent("red")))));
  EXPECT_THAT(ValueParser::Parse("[f(red/* x */"),
              ElementsAre(SimpleBlockIsSquare(
                  ElementsAre(FunctionIs("f", ElementsAre(TokenIsIdent("red")))))));
}

TEST(ValueParser, Selector) {
  // Due to a quirk of CSS error handling, this is valid. If we reach the EOF before we reach an end
  // token when parsing a simple block, it is a parser error but the block is returned.
  // This can be confirmed with Javascript which lets parsing single selectors, for example:
  //
  // ```
  // document.querySelector("div[class=cls").style.color = "red";
  // ```
  EXPECT_THAT(ValueParser::Parse("a[ key |= value "),
              ElementsAre(TokenIsIdent("a"),
                          SimpleBlockIsSquare(ElementsAre(
                              TokenIsWhitespace(" "), TokenIsIdent("key"), TokenIsWhitespace(" "),
                              TokenIsDelim('|'), TokenIsDelim('='), TokenIsWhitespace(" "),
                              TokenIsIdent("value"), TokenIsWhitespace(" ")))));

  // The parsed values match both with and without the closing "]" token.
  EXPECT_THAT(ValueParser::Parse("a[ key |= value ]"),
              ElementsAre(TokenIsIdent("a"),
                          SimpleBlockIsSquare(ElementsAre(
                              TokenIsWhitespace(" "), TokenIsIdent("key"), TokenIsWhitespace(" "),
                              TokenIsDelim('|'), TokenIsDelim('='), TokenIsWhitespace(" "),
                              TokenIsIdent("value"), TokenIsWhitespace(" ")))));
}

}  // namespace donner::css::parser
