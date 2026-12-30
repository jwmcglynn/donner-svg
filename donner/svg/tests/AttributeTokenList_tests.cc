#include "donner/svg/AttributeTokenList.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>
#include <string_view>

#include "donner/base/DomError.h"
#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/svg/SVGAElement.h"
#include "donner/svg/SVGDocument.h"

using testing::ElementsAre;
using testing::Eq;
using testing::IsEmpty;
using testing::Optional;

namespace donner::svg {
namespace {

/// The other functions are also tested through \ref SVGElement::classList and its family.
class AttributeTokenListTest : public testing::Test {
protected:
  SVGDocument document_;
  SVGElement element_ = SVGAElement::Create(document_);
  AttributeTokenList list_{element_, "rel"};
};

TEST_F(AttributeTokenListTest, ChangesOnlyItsAttribute) {
  ASSERT_THAT(element_.setAttribute("class", "c"), Succeeds());
  EXPECT_THAT(list_.text(), Eq(""));
  EXPECT_THAT(list_.tokens(), HoldsValue(IsEmpty()));
  EXPECT_THAT(list_.add("a"), Succeeds());
  EXPECT_THAT(list_.toggle("b"), HoldsValue(true));
  EXPECT_THAT(list_.text(), Eq("a b"));
  EXPECT_THAT(list_.remove("a"), Succeeds());
  EXPECT_FALSE(list_.contains("a"));
  EXPECT_TRUE(list_.contains("b"));
  EXPECT_THAT(element_.getAttribute("rel"), Optional(Eq("b")));
  EXPECT_THAT(element_.className(), Eq("c"));
}

TEST_F(AttributeTokenListTest, ShowsTheCurrentValue) {
  ASSERT_THAT(element_.setAttribute("rel", " b  a b"), Succeeds());
  EXPECT_THAT(list_.text(), Eq(" b  a b"));
  EXPECT_THAT(list_.tokens(), HoldsValue(ElementsAre("b", "a")));
}

struct ReplaceCase {
  std::string_view before;
  std::string_view token;
  std::string_view newToken;
  bool result;
  std::string_view after;
};

class AttributeTokenListReplaceTest : public AttributeTokenListTest,
                                      public testing::WithParamInterface<ReplaceCase> {};

TEST_P(AttributeTokenListReplaceTest, GivesTokens) {
  const ReplaceCase& param = GetParam();
  ASSERT_THAT(element_.setAttribute("rel", param.before), Succeeds());
  EXPECT_THAT(list_.replace(param.token, param.newToken), HoldsValue(param.result));
  EXPECT_THAT(list_.text(), Eq(param.after));
}

INSTANTIATE_TEST_SUITE_P(Cases, AttributeTokenListReplaceTest,
                         testing::Values(ReplaceCase{"a b c", "b", "d", true, "a d c"},
                                         ReplaceCase{"a b c", "c", "a", true, "a b"},
                                         ReplaceCase{"a b c", "a", "c", true, "c b"},
                                         ReplaceCase{" a  b a", "a", "a", true, "a b"},
                                         ReplaceCase{" a  b a", "c", "d", false, " a  b a"},
                                         ReplaceCase{"", "a", "b", false, ""}));

TEST_F(AttributeTokenListTest, ReplaceReportsAnEmptyNameFirst) {
  EXPECT_THAT(list_.replace("a b", ""), IsDomError(DomErrorType::SyntaxError));
  EXPECT_THAT(list_.replace("", "a b"), IsDomError(DomErrorType::SyntaxError));
  EXPECT_THAT(list_.replace("a b", "a"), IsDomError(DomErrorType::InvalidCharacterError));
  EXPECT_THAT(list_.replace("a", "a b"), IsDomError(DomErrorType::InvalidCharacterError));
  EXPECT_THAT(element_.getAttribute("rel"), Eq(std::nullopt));
}

}  // namespace
}  // namespace donner::svg
