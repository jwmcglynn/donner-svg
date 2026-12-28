#include "donner/base/parser/DataUrlParser.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "donner/base/RcString.h"
#include "gmock/gmock.h"

namespace donner::parser {

using testing::Eq;
using testing::VariantWith;

namespace {

/// Matches the result of a `data:` URL with \p mimeType and the bytes of \p data.
auto IsData(std::string_view mimeType, std::string_view data) {
  return VariantWith<DataUrlParser::Result>(testing::AllOf(
      testing::Field("kind", &DataUrlParser::Result::kind, Eq(DataUrlParser::Result::Kind::Data)),
      testing::Field("mimeType", &DataUrlParser::Result::mimeType, Eq(std::string(mimeType))),
      testing::Field("payload", &DataUrlParser::Result::payload,
                     VariantWith<std::vector<uint8_t>>(testing::ElementsAreArray(
                         std::vector<uint8_t>(data.begin(), data.end()))))));
}

}  // namespace

TEST(DataUrlParser, Invalid) {
  EXPECT_THAT(DataUrlParser::Parse("data:"),
              VariantWith<DataUrlParserError>(Eq(DataUrlParserError::InvalidDataUrl)));
  EXPECT_THAT(DataUrlParser::Parse("data:image/png;base64"),
              VariantWith<DataUrlParserError>(Eq(DataUrlParserError::InvalidDataUrl)));
}

TEST(DataUrlParser, RejectsInputLargerThanLimit) {
  DataUrlParser::Options options;
  options.maximumInputSize = 3;
  EXPECT_THAT(DataUrlParser::Parse("data:,x", options),
              VariantWith<DataUrlParserError>(Eq(DataUrlParserError::InputTooLarge)));
}

TEST(DataUrlParser, RejectsExternalUrlBeforeCopyingOversizedPayload) {
  DataUrlParser::Options options;
  options.maximumExternalUrlSize = 3;
  EXPECT_THAT(DataUrlParser::Parse("asset.png", options),
              VariantWith<DataUrlParserError>(Eq(DataUrlParserError::InputTooLarge)));
  EXPECT_TRUE(std::holds_alternative<DataUrlParser::Result>(
      DataUrlParser::Parse("data:,asset.png", options)));
}

TEST(DataUrlParser, ExternalUrl) {
  auto result = DataUrlParser::Parse("http://example.com/foo.png");
  ASSERT_TRUE(std::holds_alternative<DataUrlParser::Result>(result));
  const auto& r = std::get<DataUrlParser::Result>(result);
  EXPECT_EQ(r.kind, DataUrlParser::Result::Kind::ExternalUrl);
  ASSERT_TRUE(std::holds_alternative<RcString>(r.payload));
  EXPECT_EQ(std::get<RcString>(r.payload), "http://example.com/foo.png");
}

TEST(DataUrlParser, SimpleText) {
  auto result = DataUrlParser::Parse("data:,Hello%2C%20World%21");
  ASSERT_TRUE(std::holds_alternative<DataUrlParser::Result>(result));
  const auto& r = std::get<DataUrlParser::Result>(result);
  EXPECT_EQ(r.kind, DataUrlParser::Result::Kind::Data);
  EXPECT_EQ(r.mimeType, "");

  std::string_view expectedStr = "Hello, World!";
  EXPECT_THAT(r.payload,
              testing::VariantWith<std::vector<uint8_t>>(testing::ElementsAreArray(expectedStr)));
}

TEST(DataUrlParser, SimpleBase64) {
  auto result = DataUrlParser::Parse("data:text/plain;base64,SGVsbG8sIFdvcmxkIQ==");
  ASSERT_TRUE(std::holds_alternative<DataUrlParser::Result>(result));
  const auto& r = std::get<DataUrlParser::Result>(result);
  EXPECT_EQ(r.kind, DataUrlParser::Result::Kind::Data);
  EXPECT_EQ(r.mimeType, "text/plain");

  const std::string_view expectedStr = "Hello, World!";
  EXPECT_THAT(r.payload,
              testing::VariantWith<std::vector<uint8_t>>(testing::ElementsAreArray(expectedStr)));
}

TEST(DataUrlParser, MimeTypeWithParameters) {
  auto result =
      DataUrlParser::Parse("data:text/html;charset=utf-8,%3Ch1%3EHello%2C%20World%21%3C%2Fh1%3E");
  ASSERT_TRUE(std::holds_alternative<DataUrlParser::Result>(result));
  const auto& r = std::get<DataUrlParser::Result>(result);
  EXPECT_EQ(r.kind, DataUrlParser::Result::Kind::Data);
  EXPECT_EQ(r.mimeType, "text/html");

  const std::string_view expectedStr = "<h1>Hello, World!</h1>";
  EXPECT_THAT(r.payload,
              testing::VariantWith<std::vector<uint8_t>>(testing::ElementsAreArray(expectedStr)));
}

TEST(DataUrlParser, MimeTypeWithParametersAndBase64) {
  auto result =
      DataUrlParser::Parse("data:text/html;charset=utf-8;base64,PGgxPkhlbGxvLCBXb3JsZCE8L2gxPg==");
  ASSERT_TRUE(std::holds_alternative<DataUrlParser::Result>(result));
  const auto& r = std::get<DataUrlParser::Result>(result);
  EXPECT_EQ(r.kind, DataUrlParser::Result::Kind::Data);
  EXPECT_EQ(r.mimeType, "text/html");

  const std::string_view expectedStr = "<h1>Hello, World!</h1>";
  EXPECT_THAT(r.payload,
              testing::VariantWith<std::vector<uint8_t>>(testing::ElementsAreArray(expectedStr)));
}

TEST(DataUrlParser, FontWoff) {
  auto result = DataUrlParser::Parse("data:application/x-font-woff;charset=utf-8;base64,d09GRg==");
  ASSERT_TRUE(std::holds_alternative<DataUrlParser::Result>(result));
  const auto& r = std::get<DataUrlParser::Result>(result);
  EXPECT_EQ(r.kind, DataUrlParser::Result::Kind::Data);
  EXPECT_EQ(r.mimeType, "application/x-font-woff");

  EXPECT_THAT(r.payload,
              testing::VariantWith<std::vector<uint8_t>>(testing::ElementsAre('w', 'O', 'F', 'F')));
}

/// @test that a valid URL-encoded data URL with an explicit MIME type is decoded.
TEST(DataUrlParser, UrlEncodedWithMime) {
  // Here, the comma separates the MIME type from the data.
  // "hello%20world" should URL-decode to "hello world".
  auto result = DataUrlParser::Parse("data:text/plain,hello%20world");
  ASSERT_TRUE(std::holds_alternative<DataUrlParser::Result>(result));
  const auto& r = std::get<DataUrlParser::Result>(result);
  EXPECT_EQ(r.kind, DataUrlParser::Result::Kind::Data);
  EXPECT_EQ(r.mimeType, "text/plain");

  const std::string_view expectedStr = "hello world";
  EXPECT_THAT(r.payload,
              testing::VariantWith<std::vector<uint8_t>>(testing::ElementsAreArray(expectedStr)));
}

/// @test that a valid URL-encoded data URL without an explicit MIME type is decoded.
TEST(DataUrlParser, UrlEncodedNoMime) {
  // With no explicit MIME type, defaults to text/plain.
  auto result = DataUrlParser::Parse("data:,hello%20world");
  ASSERT_TRUE(std::holds_alternative<DataUrlParser::Result>(result));
  const auto& r = std::get<DataUrlParser::Result>(result);
  EXPECT_EQ(r.kind, DataUrlParser::Result::Kind::Data);
  EXPECT_EQ(r.mimeType, "");

  const std::string_view expectedStr = "hello world";
  EXPECT_THAT(r.payload,
              testing::VariantWith<std::vector<uint8_t>>(testing::ElementsAreArray(expectedStr)));
}

/// @test that the first '#' ends the data, and that nothing after it is read as data.
TEST(DataUrlParser, FragmentIsNotData) {
  const auto dataIs = [](std::string_view expected) {
    return VariantWith<DataUrlParser::Result>(
        testing::Field("payload", &DataUrlParser::Result::payload,
                       VariantWith<std::vector<uint8_t>>(testing::ElementsAreArray(expected))));
  };
  EXPECT_THAT(DataUrlParser::Parse("data:text/plain,a#b"), dataIs("a"));
  EXPECT_THAT(DataUrlParser::Parse("data:text/plain,a%23b#c"), dataIs("a#b"));
  EXPECT_THAT(DataUrlParser::Parse("data:text/plain,a?b,c#d,e#f"), dataIs("a?b,c"));
  EXPECT_THAT(DataUrlParser::Parse("data:text/plain,a #b"), dataIs("a "));
  EXPECT_THAT(DataUrlParser::Parse("data:text/plain,#a"), dataIs(""));
  EXPECT_THAT(DataUrlParser::Parse("data:text/plain;base64,dGVzdA==#view"), dataIs("test"));
  EXPECT_THAT(DataUrlParser::Parse("data:text/plain;base64,dGVz#dA=="), dataIs("tes"));
  EXPECT_THAT(DataUrlParser::Parse("data:text/plain;base64,dGVzdA==#!!"), dataIs("test"));
}

/// @test that a comma after the '#' does not start the data.
TEST(DataUrlParser, FragmentBeforeTheComma) {
  for (const std::string_view uri :
       {"data:#", "data:#,a", "data:text/plain#,a", "data:text/plain;base64#,dGVzdA=="}) {
    SCOPED_TRACE(uri);
    EXPECT_THAT(DataUrlParser::Parse(uri),
                VariantWith<DataUrlParserError>(Eq(DataUrlParserError::InvalidDataUrl)));
  }
}

/// @test that an external URL keeps its fragment.
TEST(DataUrlParser, ExternalUrlKeepsItsFragment) {
  EXPECT_THAT(DataUrlParser::Parse("a.svg#b,c"),
              VariantWith<DataUrlParser::Result>(
                  testing::Field("payload", &DataUrlParser::Result::payload,
                                 VariantWith<RcString>(Eq(RcString("a.svg#b,c"))))));
}

/// @test that an invalid base64 data URL is handled appropriately.
TEST(DataUrlParser, InvalidBase64) {
  // "!!!!" is not valid base64 and should result in an error.
  auto result = DataUrlParser::Parse("data:image/png;base64,!!!!");
  EXPECT_THAT(result, VariantWith<DataUrlParserError>(Eq(DataUrlParserError::InvalidDataUrl)));
}

/// @test that base64 data is percent-decoded once before the base64 is decoded.
TEST(DataUrlParser, Base64DataIsPercentDecoded) {
  for (const std::string_view data : {"dGVzdA==", "dGVzdA", "dGVzdA%3D%3D", "dGVzdA%3d%3d",
                                      "dGVz%64A==", "dGVz%0AdA==", "%20dGVz%09%0C%0D%20dA==%0A",
                                      "%64%47%56%7A%64%41%3D%3D", "dGVzdA%3D%3D#view"}) {
    SCOPED_TRACE(data);
    EXPECT_THAT(DataUrlParser::Parse("data:text/plain;base64," + std::string(data)),
                IsData("text/plain", "test"));
  }

  for (const std::string_view data : {"+/+/", "%2B%2F%2b%2f"}) {
    SCOPED_TRACE(data);
    EXPECT_THAT(DataUrlParser::Parse("data:;base64," + std::string(data)),
                IsData("", "\xFB\xFF\xBF"));
  }
}

/// @test that the marker ignores ASCII case, spaces after the ';' and white space before the ','.
TEST(DataUrlParser, Base64MarkerIgnoresCaseAndSpaces) {
  for (const std::string_view marker :
       {";base64", ";BASE64", ";bAsE64", "; base64", ";   Base64", ";base64 ", "; BASE64  "}) {
    SCOPED_TRACE(marker);
    const std::string end = std::string(marker) + ",dGVzdA==";
    EXPECT_THAT(DataUrlParser::Parse("data:text/plain" + end), IsData("text/plain", "test"));
    EXPECT_THAT(DataUrlParser::Parse("data:text/plain;charset=utf-8" + end),
                IsData("text/plain", "test"));
    EXPECT_THAT(DataUrlParser::Parse("data:" + end), IsData("", "test"));
  }
}

/// @test that similar text is not a marker, so the data is only percent-decoded.
TEST(DataUrlParser, NotABase64Marker) {
  for (const std::string_view metadata :
       {"text/plain", "text/plain;base64;charset=utf-8", "text/plain;base64;", "text/plain;base64x",
        "text/plain;xbase64", "text/plain;base 64", "text/plain;base6", "text/plain;%62ase64",
        "text/plain;charset=base64"}) {
    SCOPED_TRACE(metadata);
    EXPECT_THAT(DataUrlParser::Parse("data:" + std::string(metadata) + ",dGVzdA%3D="),
                IsData("text/plain", "dGVzdA=="));
  }
  EXPECT_THAT(DataUrlParser::Parse("data:base64,dGVzdA%3D="), IsData("base64", "dGVzdA=="));
  EXPECT_THAT(DataUrlParser::Parse("data:,dGVzdA%3D="), IsData("", "dGVzdA=="));
}

/// @test that data which is not base64 after one percent-decoding is an error.
TEST(DataUrlParser, InvalidPercentEncodedBase64) {
  for (const std::string_view url :
       {"data:;base64,dGVzdA%", "data:;base64,dGVzdA%3", "data:;base64,dGVzdA%3G",
        "data:;base64,dGVzdA%253D%253D", "data:;base64,dGVz%00dA==", "data:;base64,dGVz%0BdA==",
        "data:;base64,dGVz%23dA==", "data:;base64,%2D%5F%2D%5F", "data:;base64,dGVz%C3%A9",
        "data:;BASE64,!!!!", "data:; base64,!!!!"}) {
    SCOPED_TRACE(url);
    EXPECT_THAT(DataUrlParser::Parse(url),
                VariantWith<DataUrlParserError>(Eq(DataUrlParserError::InvalidDataUrl)));
  }
}

/// @test that the limit counts the bytes of the URL as written, not after percent-decoding.
TEST(DataUrlParser, InputLimitCountsPercentEncodedBase64) {
  constexpr std::string_view kUrl = "data:;base64,%64%47%56%7A";
  DataUrlParser::Options options;
  options.maximumInputSize = kUrl.size();
  EXPECT_THAT(DataUrlParser::Parse(kUrl, options), IsData("", "tes"));
  options.maximumInputSize = kUrl.size() - 1;
  EXPECT_THAT(DataUrlParser::Parse(kUrl, options),
              VariantWith<DataUrlParserError>(Eq(DataUrlParserError::InputTooLarge)));
}

}  // namespace donner::parser
