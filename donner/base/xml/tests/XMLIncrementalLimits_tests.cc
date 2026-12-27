#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

#include "donner/base/RcString.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLIncrementalParser.h"
#include "donner/base/xml/XMLParser.h"

using testing::HasSubstr;

namespace donner::xml {
namespace {

/// Parse one opening tag under an explicit input ceiling, leaving every other limit at its default.
ParseResult<XMLDocument> ParseOpeningTagWithInputLimit(std::string_view openingTag,
                                                       std::size_t maximumInputSize) {
  XMLParser::Options options;
  options.maximumInputSize = maximumInputSize;
  return XMLIncrementalParser::ParseOpeningTag(openingTag, options);
}

MATCHER_P2(ParsedElementAttributeIs, attributeName, valueMatcher,
           "parses into an element whose attribute '" + std::string(attributeName) + "' " +
               testing::DescribeMatcher<std::optional<RcString>>(valueMatcher, negation)) {
  if (arg.hasError()) {
    *result_listener << "parse failed with " << arg.error();
    return false;
  }

  const std::optional<XMLNode> element = arg.result().root().firstChild();
  if (!element.has_value()) {
    *result_listener << "parsed document has no child node";
    return false;
  }

  return testing::ExplainMatchResult(valueMatcher, element->getAttribute(attributeName),
                                     result_listener);
}

/// Sweep the caller-supplied input ceiling above, at, and below the opening tag's own byte count.
void ExpectOpeningTagInputLimitBoundary(std::string_view openingTag) {
  SCOPED_TRACE(testing::Message() << "opening tag " << openingTag << " (" << openingTag.size()
                                  << " bytes)");
  {
    SCOPED_TRACE("ceiling above the input size");
    EXPECT_THAT(ParseOpeningTagWithInputLimit(openingTag, openingTag.size() + 4),
                ParsedElementAttributeIs("a", testing::Optional(RcString("1"))));
  }
  {
    SCOPED_TRACE("ceiling equal to the input size");
    EXPECT_THAT(ParseOpeningTagWithInputLimit(openingTag, openingTag.size()),
                ParsedElementAttributeIs("a", testing::Optional(RcString("1"))));
  }
  {
    SCOPED_TRACE("ceiling below the input size");
    EXPECT_THAT(ParseOpeningTagWithInputLimit(openingTag, openingTag.size() - 1),
                ParseErrorIs("XML source exceeds maximum input size"));
  }
}

TEST(XMLIncrementalLimits, RawInputFragmentEntryPointsRejectMalformedBytes) {
  EXPECT_THAT(XMLIncrementalParser::ParseAttribute("a='\x80'"),
              ParseErrorIs(HasSubstr("Invalid UTF-8")));
  EXPECT_THAT(XMLIncrementalParser::ParseOpeningTag("<node a='\x80'>"),
              ParseErrorIs(HasSubstr("Invalid UTF-8")));
  EXPECT_THAT(XMLIncrementalParser::ParsePcdata("\x80"), ParseErrorIs(HasSubstr("Invalid UTF-8")));
  EXPECT_THAT(XMLIncrementalParser::ParseTextLikeNode("<!--\x80-->"),
              ParseErrorIs(HasSubstr("Invalid UTF-8")));
  EXPECT_THAT(XMLIncrementalParser::ParseElement("<node>\x80</node>"),
              ParseErrorIs(HasSubstr("Invalid UTF-8")));
}

TEST(XMLIncrementalLimits, RawInputOpeningTagRespectsCallerLimitBeforeValidation) {
  const std::string valid = "<node a='\xC3\xA9'>";
  EXPECT_THAT(ParseOpeningTagWithInputLimit(valid, valid.size()), NoParseError());
  const std::string invalid = "<node a='\x80'>";
  EXPECT_THAT(ParseOpeningTagWithInputLimit(invalid, invalid.size()),
              ParseErrorIs(HasSubstr("Invalid UTF-8")));
  EXPECT_THAT(ParseOpeningTagWithInputLimit(invalid, invalid.size() - 1),
              ParseErrorIs("XML source exceeds maximum input size"));
}

TEST(XMLIncrementalLimits, OpeningTagInputLimitBoundsOrdinaryTag) {
  ExpectOpeningTagInputLimitBoundary(R"(<rect a="1">)");
}

TEST(XMLIncrementalLimits, OpeningTagInputLimitBoundsSelfClosingTag) {
  ExpectOpeningTagInputLimitBoundary(R"(<rect a="1"/>)");
}

TEST(XMLIncrementalLimits, OpeningTagInputLimitRejectsOversizedInput) {
  std::string oversized = R"(<rect a=")";
  oversized.append(64 * 1024, 'x');
  oversized.append(R"(">)");

  EXPECT_THAT(ParseOpeningTagWithInputLimit(oversized, 32),
              ParseErrorIs("XML source exceeds maximum input size"));
}

TEST(XMLIncrementalLimits, OpeningTagInputLimitDoesNotWrapAtMaximumCeiling) {
  EXPECT_THAT(
      ParseOpeningTagWithInputLimit(R"(<rect a="1">)", std::numeric_limits<std::size_t>::max()),
      ParsedElementAttributeIs("a", testing::Optional(RcString("1"))));
}

TEST(XMLIncrementalLimits, OpeningTagInputLimitKeepsParserDiagnosticsForBoundedMalformedTags) {
  EXPECT_THAT(ParseOpeningTagWithInputLimit("<rect", 64),
              ParseErrorIs("Opening tag is missing '>'"));
  EXPECT_THAT(ParseOpeningTagWithInputLimit("<rect a>", 64),
              ParseErrorIs("Attribute name without value, expected '=' followed by a string"));
}

TEST(XMLIncrementalLimits, OpeningTagInputLimitPreservesOtherCallerLimits) {
  XMLParser::Options attributesPerElement;
  attributesPerElement.maximumInputSize = 64;
  attributesPerElement.maxAttributesPerElement = 1;
  EXPECT_THAT(XMLIncrementalParser::ParseOpeningTag(R"(<rect a="1" b="2">)", attributesPerElement),
              ParseErrorIs("Maximum attributes-per-element count exceeded"));

  XMLParser::Options totalAttributes;
  totalAttributes.maximumInputSize = 64;
  totalAttributes.maxTotalAttributes = 1;
  EXPECT_THAT(XMLIncrementalParser::ParseOpeningTag(R"(<rect a="1" b="2">)", totalAttributes),
              ParseErrorIs("Maximum total attribute count exceeded"));
}

}  // namespace

}  // namespace donner::xml
