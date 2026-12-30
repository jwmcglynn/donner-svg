#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <sstream>
#include <string>

#include "donner/base/json/JsonParser.h"
#include "donner/base/json/JsonSerializer.h"

namespace donner::json {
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

const JsonValue& RequireMember(const JsonValue& object, std::string_view key) {
  const JsonValue* member = object.find(key);
  EXPECT_THAT(member, NotNull()) << "Missing object member: " << key;
  static const JsonValue kNull;
  return member != nullptr ? *member : kNull;
}

TEST(JsonTest, ParsesPrimitivesExactIntegersEscapesAndUtf8) {
  const std::string input =
      R"({"n":42.5,"i":42,"neg":-3,"imin":-9223372036854775808,)"
      R"("imax":9223372036854775807,"umax":18446744073709551615,)"
      R"("zero":-0,"tiny":1e-400,"ok":true,"no":false,"empty":null,)"
      R"("dup":1,"dup":2,"esc":"\"\\/\b\f\n\r\t\u0041","emoji":"\uD83D\uDE00"})";
  const JsonResult result = ParseJson(input);
  const JsonValue* root = std::get_if<JsonValue>(&result);
  ASSERT_THAT(root, NotNull()) << std::get<JsonError>(result).message;
  ASSERT_TRUE(root->isObject());

  EXPECT_THAT(RequireMember(*root, "n").toDouble(), testing::Optional(42.5));
  ASSERT_TRUE(RequireMember(*root, "i").isUnsigned());
  EXPECT_THAT(RequireMember(*root, "i").toUInt64(), testing::Optional(42u));
  EXPECT_THAT(RequireMember(*root, "i").toInt64(), testing::Optional(42));
  EXPECT_TRUE(JsonValue(std::int64_t{42}) == JsonValue(std::uint64_t{42}));
  EXPECT_FALSE(JsonValue(std::int64_t{-1}) == JsonValue(std::uint64_t{1}));

  ASSERT_TRUE(RequireMember(*root, "neg").isInteger());
  EXPECT_THAT(RequireMember(*root, "neg").toInt64(), testing::Optional(-3));
  EXPECT_EQ(RequireMember(*root, "neg").toUInt64(), std::nullopt);

  EXPECT_THAT(RequireMember(*root, "imin").toInt64(),
              testing::Optional(std::numeric_limits<std::int64_t>::min()));
  EXPECT_THAT(RequireMember(*root, "imax").toInt64(),
              testing::Optional(std::numeric_limits<std::int64_t>::max()));
  EXPECT_THAT(RequireMember(*root, "umax").toUInt64(),
              testing::Optional(std::numeric_limits<std::uint64_t>::max()));
  EXPECT_EQ(RequireMember(*root, "umax").toInt64(), std::nullopt);

  const JsonValue& zero = RequireMember(*root, "zero");
  ASSERT_TRUE(zero.isFloat());
  EXPECT_THAT(zero.toDouble(), testing::Optional(0.0));
  EXPECT_TRUE(std::signbit(*zero.asFloat()));
  EXPECT_THAT(RequireMember(*root, "tiny").toDouble(), testing::Optional(0.0));
  EXPECT_THAT(*RequireMember(*root, "ok").asBool(), Eq(true));
  EXPECT_THAT(*RequireMember(*root, "no").asBool(), Eq(false));
  EXPECT_TRUE(RequireMember(*root, "empty").isNull());
  EXPECT_THAT(RequireMember(*root, "dup").toUInt64(), testing::Optional(2u));
  EXPECT_THAT(*RequireMember(*root, "esc").asString(), Eq("\"\\/\b\f\n\r\tA"));
  EXPECT_THAT(*RequireMember(*root, "emoji").asString(), Eq("\xF0\x9F\x98\x80"));

  std::ostringstream os;
  os << zero.type() << "," << DuplicateKeyPolicy::Reject;
  EXPECT_EQ(os.str(), "Float,Reject");
}

TEST(JsonTest, SerializesOrderedPrettySortedAndRoundTripsTypes) {
  JsonValue obj = JsonValue::MakeObject();
  EXPECT_TRUE(obj.set("z", JsonValue(std::int64_t{-7})));
  EXPECT_TRUE(obj.set("a", JsonValue(std::uint64_t{99})));
  EXPECT_TRUE(obj.set("f", JsonValue(1.0)));
  EXPECT_TRUE(obj.set("s", JsonValue(std::string("line\n\x01\""))));
  EXPECT_TRUE(obj.set("nan", JsonValue(std::numeric_limits<double>::quiet_NaN())));

  const std::string compactOrdered = SerializeJson(obj);
  EXPECT_EQ(compactOrdered, R"({"z":-7,"a":99,"f":1.0,"s":"line\n\u0001\"","nan":null})");

  const std::string compactSorted =
      SerializeJson(obj, JsonSerializeOptions{.indent = -1, .sortObjectKeys = true});
  EXPECT_EQ(compactSorted, R"({"a":99,"f":1.0,"nan":null,"s":"line\n\u0001\"","z":-7})");

  const std::string pretty =
      SerializeJson(obj, JsonSerializeOptions{.indent = 2, .sortObjectKeys = false});
  EXPECT_EQ(pretty,
            "{\n  \"z\": -7,\n  \"a\": 99,\n  \"f\": 1.0,\n  \"s\": \"line\\n\\u0001\\\"\",\n  "
            "\"nan\": null\n}");

  const std::string zeroIndent =
      SerializeJson(obj, JsonSerializeOptions{.indent = 0, .sortObjectKeys = false});
  EXPECT_EQ(zeroIndent,
            "{\n\"z\": -7,\n\"a\": 99,\n\"f\": 1.0,\n\"s\": \"line\\n\\u0001\\\"\",\n\"nan\": "
            "null\n}");

  const JsonResult reparsed = ParseJson(compactOrdered);
  const JsonValue* roundTripped = std::get_if<JsonValue>(&reparsed);
  ASSERT_THAT(roundTripped, NotNull()) << std::get<JsonError>(reparsed).message;
  EXPECT_TRUE(RequireMember(*roundTripped, "f").isFloat());
  EXPECT_TRUE(RequireMember(*roundTripped, "z").isInteger());
  EXPECT_TRUE(RequireMember(*roundTripped, "a").isUnsigned());
  EXPECT_TRUE(RequireMember(*roundTripped, "nan").isNull());
  EXPECT_EQ(roundTripped->contains("z"), true);
  EXPECT_EQ(obj.erase("z"), 1u);
  EXPECT_FALSE(obj.contains("z"));
}

TEST(JsonTest, EnforcesLimitsDuplicateKeyPolicyAndRfc8259Errors) {
  JsonLimits dupReject;
  dupReject.duplicateKeys = DuplicateKeyPolicy::Reject;
  ExpectJsonError(R"({"a":1,"a":2})", JsonError::Code::DuplicateKey, dupReject);
  ExpectJsonError(R"({"outer":{"k":1,"k":2}})", JsonError::Code::DuplicateKey, dupReject);
  ExpectJsonError(R"({"a":1,"a":[1,2,3]})", JsonError::Code::DuplicateKey, dupReject);

  JsonLimits zeroDepth;
  zeroDepth.maxDepth = 0;
  ExpectJsonError("[]", JsonError::Code::NestingTooDeep, zeroDepth);
  ExpectJsonError("{}", JsonError::Code::NestingTooDeep, zeroDepth);
  ASSERT_TRUE(std::holds_alternative<JsonValue>(ParseJson("42", zeroDepth)));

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

  ExpectJsonError("", JsonError::Code::SyntaxError);
  ExpectJsonError("01", JsonError::Code::InvalidNumber);
  ExpectJsonError("1e400", JsonError::Code::InvalidNumber);
  ExpectJsonError("1" + std::string(400, '0') + "e-1", JsonError::Code::InvalidNumber);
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
}  // namespace donner::json
