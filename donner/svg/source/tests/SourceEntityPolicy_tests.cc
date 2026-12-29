/// @file
/// The limit of entity references of a view also holds for its edits.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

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

/// Edits without a reference, after which the document has one more.
struct ActivationCase {
  std::string name;
  std::string content;           ///< Content behind an element with the only allowed reference.
  std::vector<TextEdit> drafts;  ///< Edits that stay drafts because of their syntax.
  TextEdit last;

  friend std::ostream& operator<<(std::ostream& os, const ActivationCase& param) {
    return os << param.name;
  }
};

/// The second parameter tells whether the user types.
class ActivatedReferenceTest : public testing::TestWithParam<std::tuple<ActivationCase, bool>> {
protected:
  /// Replace the text of \p edit in the pane, but only the bytes that differ.
  static SourceEditResult type(SourceView& view, const TextEdit& edit) {
    const std::size_t start = view.paneText().find(edit.needle);
    EXPECT_THAT(start, Ne(std::string::npos)) << edit.needle;
    const std::size_t same = static_cast<std::size_t>(
        std::ranges::mismatch(edit.needle, edit.replacement).in1 - edit.needle.begin());
    return view.applyEdit(SourceEdit{.start = start + same,
                                     .end = start + edit.needle.size(),
                                     .replacement = edit.replacement.substr(same),
                                     .deferDraftRetry = std::get<1>(GetParam())});
  }
};

/// The references of the whole result count, not only those in the edit.
TEST_P(ActivatedReferenceTest, IsRefusedOverTheLimit) {
  const ActivationCase& param = std::get<0>(GetParam());
  SourceView::Options options;
  options.maxEntitySubstitutions = 1;
  const std::string source = ApplyToText(Source(), {"</svg>", param.content + "</svg>"});
  SourceView view = OpenView(source, options);
  for (const TextEdit& draft : param.drafts) {
    EXPECT_THAT(type(view, draft).keptAsDraft, Eq(true));
  }

  EXPECT_THAT(type(view, param.last), IsLimitDraft());
  EXPECT_THAT(view.sourceText(), Eq(source));
  EXPECT_THAT(view.hasLimitError(), Eq(true));
  EXPECT_THAT(view.retryDrafts(), Eq(0u));
  EXPECT_THAT(OpenError(view.paneText(), options), Ne(std::nullopt));

  const std::string pane = view.paneText();
  EXPECT_THAT(
      view.applyEdit(SourceEdit{
          .start = pane.rfind("&paint;"), .end = pane.rfind("&paint;") + 7, .replacement = "blue"}),
      IsAccepted());
  EXPECT_THAT(view.drafts().entries(), IsEmpty());
  EXPECT_THAT(view.hasLimitError(), Eq(false));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0, options), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Edits, ActivatedReferenceTest,
    testing::Combine(
        testing::Values(
            ActivationCase{
                "CommentStartRemoved", "<!--<g class=\"&paint;\"/>-->", {}, {"<!--<g", "<g"}},
            ActivationCase{
                "CDataStartRemoved", "<text><![CDATA[&paint;]]></text>", {}, {"<![CDATA[&", "&"}},
            ActivationCase{"InstructionStartRemoved", "<?p &paint;?>", {}, {"<?p &", "&"}},
            ActivationCase{"DraftIsCompletedBehindIt",
                           "<a/><b/>",
                           {{"<a/>", "<g class=\"&paint;\"><a/>"}},
                           {"<b/>", "<b/></g>"}}),
        testing::Bool()),
    [](const testing::TestParamInfo<ActivatedReferenceTest::ParamType>& info) {
      return std::get<0>(info.param).name + (std::get<1>(info.param) ? "_WhileTyping" : "_AtOnce");
    });

}  // namespace
}  // namespace donner::svg::source
