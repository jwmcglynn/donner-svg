#include "donner/lottie/JsonParser.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <string>

namespace donner::lottie {
namespace {

using testing::Eq;
using testing::NotNull;

void ExpectJsonError(std::string_view input, JsonError::Code expectedCode,
                     const JsonLimits& limits = {}) {
  const JsonResult result = ParseJson(input, limits);
  const JsonError* error = std::get_if<JsonError>(&result);
  ASSERT_THAT(error, NotNull()) << "Expected JSON error " << expectedCode
                                << " for input: " << input;
  EXPECT_EQ(error->code, expectedCode) << error->message;
}

TEST(JsonParserTest, ParsesPrimitivesArraysEscapesAndUtf8) {
  const JsonResult result =
      ParseJson(R"({"n":42.5,"neg":-3,"zero":-0,"tiny":1e-400,"ok":true,"no":false,"empty":null,)"
                R"("dup":1,"dup":2,"esc":"\"\\/\b\f\n\r\t\u0041","emoji":"\uD83D\uDE00"})");
  const JsonValue* root = std::get_if<JsonValue>(&result);
  ASSERT_THAT(root, NotNull()) << std::get<JsonError>(result).message;
  ASSERT_EQ(root->type(), JsonValue::Type::Object);

  const JsonValue* n = root->find("n");
  ASSERT_THAT(n, NotNull());
  ASSERT_THAT(n->asNumber(), NotNull());
  EXPECT_THAT(*n->asNumber(), Eq(42.5));

  const JsonValue* neg = root->find("neg");
  ASSERT_THAT(neg, NotNull());
  ASSERT_THAT(neg->asNumber(), NotNull());
  EXPECT_THAT(*neg->asNumber(), Eq(-3.0));

  const JsonValue* tiny = root->find("tiny");
  ASSERT_THAT(tiny, NotNull());
  ASSERT_THAT(tiny->asNumber(), NotNull());
  EXPECT_THAT(*tiny->asNumber(), Eq(0.0));

  const JsonValue* ok = root->find("ok");
  ASSERT_THAT(ok, NotNull());
  ASSERT_THAT(ok->asBool(), NotNull());
  EXPECT_THAT(*ok->asBool(), Eq(true));

  const JsonValue* no = root->find("no");
  ASSERT_THAT(no, NotNull());
  ASSERT_THAT(no->asBool(), NotNull());
  EXPECT_THAT(*no->asBool(), Eq(false));

  const JsonValue* empty = root->find("empty");
  ASSERT_THAT(empty, NotNull());
  EXPECT_EQ(empty->type(), JsonValue::Type::Null);

  const JsonValue* dup = root->find("dup");
  ASSERT_THAT(dup, NotNull());
  ASSERT_THAT(dup->asNumber(), NotNull());
  EXPECT_THAT(*dup->asNumber(), Eq(2.0));

  const JsonValue* esc = root->find("esc");
  ASSERT_THAT(esc, NotNull());
  ASSERT_THAT(esc->asString(), NotNull());
  EXPECT_THAT(*esc->asString(), Eq("\"\\/\b\f\n\r\tA"));

  const JsonValue* emoji = root->find("emoji");
  ASSERT_THAT(emoji, NotNull());
  ASSERT_THAT(emoji->asString(), NotNull());
  EXPECT_THAT(*emoji->asString(), Eq("\xF0\x9F\x98\x80"));
}

TEST(JsonParserTest, AcceptsRawValidUtf8ReplacementCharacter) {
  const std::string input = std::string("\"") + "\xEF\xBF\xBD" + "\"";
  const JsonResult result = ParseJson(input);
  const JsonValue* root = std::get_if<JsonValue>(&result);
  ASSERT_THAT(root, NotNull()) << std::get<JsonError>(result).message;
  ASSERT_THAT(root->asString(), NotNull());
  EXPECT_THAT(*root->asString(), Eq("\xEF\xBF\xBD"));
}

TEST(JsonParserTest, RejectsResourceLimitsWithoutRecursion) {
  JsonLimits depthLimits;
  depthLimits.maxDepth = 8;
  ExpectJsonError(std::string(10, '[') + std::string(10, ']'), JsonError::Code::NestingTooDeep,
                  depthLimits);

  JsonLimits nodeLimits;
  nodeLimits.maxNodes = 3;
  ExpectJsonError("[1,2,3]", JsonError::Code::TooManyNodes, nodeLimits);

  JsonLimits strLimits;
  strLimits.maxStringBytes = 4;
  ExpectJsonError(R"("hello")", JsonError::Code::StringTooLong, strLimits);

  JsonLimits totalStrLimits;
  totalStrLimits.maxTotalStringBytes = 5;
  ExpectJsonError(R"(["abc","def"])", JsonError::Code::TotalStringsTooLarge, totalStrLimits);

  JsonLimits objLimits;
  objLimits.maxObjectMembers = 1;
  ExpectJsonError(R"({"a":1,"b":2})", JsonError::Code::TooManyObjectMembers, objLimits);

  JsonLimits arrLimits;
  arrLimits.maxArrayElements = 2;
  ExpectJsonError("[1,2,3]", JsonError::Code::TooManyArrayElements, arrLimits);

  JsonLimits byteLimits;
  byteLimits.maxBytes = 3;
  ExpectJsonError("[1,2]", JsonError::Code::InputTooLarge, byteLimits);
}

TEST(JsonParserTest, RejectsMalformedTokensAndInvalidUtf8) {
  const std::string hugeUnderflow = "0." + std::string(400u, '0') + "1";
  const JsonResult underflowRes = ParseJson(hugeUnderflow);
  const JsonValue* underflowVal = std::get_if<JsonValue>(&underflowRes);
  ASSERT_THAT(underflowVal, NotNull()) << std::get<JsonError>(underflowRes).message;
  ASSERT_THAT(underflowVal->asNumber(), NotNull());
  EXPECT_THAT(*underflowVal->asNumber(), Eq(0.0));

  const JsonResult zeroExpRes = ParseJson("0.0e400");
  const JsonValue* zeroExpVal = std::get_if<JsonValue>(&zeroExpRes);
  ASSERT_THAT(zeroExpVal, NotNull()) << std::get<JsonError>(zeroExpRes).message;
  ASSERT_THAT(zeroExpVal->asNumber(), NotNull());
  EXPECT_THAT(*zeroExpVal->asNumber(), Eq(0.0));

  ExpectJsonError("1" + std::string(400u, '0') + "e-1", JsonError::Code::InvalidNumber);
  ExpectJsonError("", JsonError::Code::SyntaxError);
  ExpectJsonError("01", JsonError::Code::InvalidNumber);
  ExpectJsonError("1e400", JsonError::Code::InvalidNumber);
  ExpectJsonError("true false", JsonError::Code::TrailingData);
  ExpectJsonError("[1,]", JsonError::Code::SyntaxError);
  ExpectJsonError("{", JsonError::Code::SyntaxError);
  ExpectJsonError(R"("\uD800")", JsonError::Code::InvalidUtf8);
  ExpectJsonError(R"("\uD800\u0041")", JsonError::Code::InvalidUtf8);
  ExpectJsonError(R"("\uDC00")", JsonError::Code::InvalidUtf8);
  ExpectJsonError("\"\x01\"", JsonError::Code::SyntaxError);
  ExpectJsonError("\"\xC0\xAF\"", JsonError::Code::InvalidUtf8);
}

}  // namespace
}  // namespace donner::lottie
