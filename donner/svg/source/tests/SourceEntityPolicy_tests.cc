/// @file
/// The limit of entity references of a view also holds for its edits.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <string_view>

#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;
using testing::Ne;
using testing::Optional;

std::string Source() {
  return "<!DOCTYPE svg [<!ENTITY paint \"red\">]>" +
         InSvg("<rect id=\"shape\" fill=\"&paint;\"/>");
}

const TextEdit kSecondReference{"<rect", "<circle stroke='&paint;'"};

/// The parameter tells whether the user types, so that a read of the whole text has to wait.
class EntityPolicyTest : public testing::TestWithParam<bool> {};

TEST_P(EntityPolicyTest, RefusesAReferenceOverTheLimit) {
  SourceView::Options options;
  options.maxEntitySubstitutions = 1;
  SourceView view = OpenView(Source(), options);
  const SVGElement shape = view.document().querySelector("#shape").value();
  const std::uint64_t revision = view.document().handle()->revision();

  // The second edit shows that the limit stays after the first one.
  for (const std::string_view stroke : {"'&paint;'", "'&paint;&paint;'"}) {
    SCOPED_TRACE(stroke);
    const TextEdit edit{"<rect", "<circle stroke=" + std::string(stroke)};
    EXPECT_THAT(ApplyToPane(view, edit, GetParam()), IsLimitDraft());
    EXPECT_THAT(view.paneText(), Eq(ApplyToText(Source(), edit)));
    EXPECT_THAT(view.sourceText(), Eq(Source()));
    EXPECT_THAT(view.document().handle()->revision(), Eq(revision));
    EXPECT_THAT(view.document().querySelector("#shape"), Optional(IsElement(shape)));
    EXPECT_THAT(shape.type(), Eq(ElementType::Rect));
    EXPECT_THAT(shape.getAttribute("fill"), Optional(Eq("red")));
    EXPECT_THAT(ApplyToPane(view, {edit.replacement, edit.needle}, GetParam()), IsAccepted());
  }
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Typing, EntityPolicyTest, testing::Bool(),
                         [](const testing::TestParamInfo<bool>& info) {
                           return info.param ? "WhileTyping" : "AtOnce";
                         });

/// Without any allowed reference, a document can declare entities, and all other edits work.
TEST(SourceEntityPolicy, NoReferenceIsAllowed) {
  SourceView::Options options;
  options.maxEntitySubstitutions = 0;
  SourceView view = OpenView("<!DOCTYPE svg [<!ENTITY paint \"red\">]>" +
                                 InSvg("<rect id=\"shape\" class=\"&lt;\" fill=\"red\"/>"),
                             options);
  EXPECT_THAT(ApplyToPane(view, {"<rect", "<circle"}), IsAccepted());
  EXPECT_THAT(ApplyToPane(view, {"fill=\"red\"", "fill=\"blue\""}), IsAccepted());
  EXPECT_THAT(DifferencesFromFreshParse(view, 0, options), IsEmpty());

  EXPECT_THAT(ApplyToPane(view, {"blue", "&paint;"}), IsLimitDraft());
  EXPECT_THAT(view.document().querySelector("#shape")->getAttribute("fill"), Optional(Eq("blue")));
  EXPECT_THAT(ApplyToPane(view, {"&paint;", "lime"}), IsAccepted());
  EXPECT_THAT(DifferencesFromFreshParse(view, 0, options), IsEmpty());
}

/// The same edit is accepted without the limit, and a new view with the limit refuses the text.
TEST(SourceEntityPolicy, LimitDecides) {
  SourceView::Options options;
  options.maxEntitySubstitutions = 1;
  SourceView view = OpenView(Source());
  EXPECT_THAT(ApplyToPane(view, kSecondReference), IsAccepted());
  EXPECT_THAT(OpenError(view.sourceText(), options), Ne(std::nullopt));
}

}  // namespace
}  // namespace donner::svg::source
