/// @file
/// The options and limits of a view for entity references also hold for its edits.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;
using testing::Ne;
using testing::Not;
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

/// How a view reads references.
struct ReferenceCase {
  std::string name;
  std::function<void(SourceView::Options&)> setOption;
  std::string reference;
  std::string value;  ///< The value of an attribute with \ref reference.

  friend std::ostream& operator<<(std::ostream& os, const ReferenceCase& param) {
    return os << param.name;
  }
};

/// The second parameter tells whether the user types.
class ReferencePolicyTest : public testing::TestWithParam<std::tuple<ReferenceCase, bool>> {
protected:
  static SourceView::Options options() {
    SourceView::Options options;
    std::get<0>(GetParam()).setOption(options);
    return options;
  }

  static std::string attribute(std::string_view name) {
    return std::string(name) + "=\"" + std::get<0>(GetParam()).reference + "\"";
  }

  static std::string source() {
    return "<!DOCTYPE svg [<!ENTITY paint \"red\">]>" +
           InSvg("<g><rect id=\"shape\" " + attribute("class") + "/></g>");
  }
};

/// Each edit reads another part of the text again, or all of it, as the whole was read at first.
TEST_P(ReferencePolicyTest, HoldsForEdits) {
  const std::string& value = std::get<0>(GetParam()).value;
  SourceView view = OpenView(source(), options());
  SVGDocument document = view.document();
  const auto valueOf = [&document](std::string_view selector, std::string_view name) {
    return document.querySelector(selector)->getAttribute(name);
  };
  ASSERT_THAT(valueOf("#shape", "class"), Optional(Eq(value)));
  const std::vector<TextEdit> edits = {
      {"id=\"shape\"", "id=\"shape\" " + attribute("data-second")},
      {"<g>", "<g id=\"group\" " + attribute("class") + ">"},
      {"<svg ", "<svg " + attribute("class") + " "},
      {"<!DOCTYPE svg [", "<!DOCTYPE svg [<!ENTITY other \"blue\">"},
  };
  for (const TextEdit& edit : edits) {
    SCOPED_TRACE(edit.replacement);
    ApplyToPane(view, edit, std::get<1>(GetParam()));
    view.retryDrafts();
    EXPECT_THAT(view.drafts().entries(), IsEmpty());
    EXPECT_THAT(DifferencesInNodes(view, options()), IsEmpty());
  }
  EXPECT_THAT(valueOf("#shape", "class"), Optional(Eq(value)));
  EXPECT_THAT(valueOf("#shape", "data-second"), Optional(Eq(value)));
  EXPECT_THAT(valueOf("#group", "class"), Optional(Eq(value)));
  EXPECT_THAT(document.svgElement().getAttribute("class"), Optional(Eq(value)));
}

INSTANTIATE_TEST_SUITE_P(
    Options, ReferencePolicyTest,
    testing::Combine(
        testing::Values(
            ReferenceCase{"Default", [](SourceView::Options&) {}, "&paint;", "red"},
            ReferenceCase{"WithoutCustomEntities",
                          [](SourceView::Options& options) { options.parseCustomEntities = false; },
                          "&paint;", "&paint;"},
            ReferenceCase{"DepthZero",
                          [](SourceView::Options& options) { options.maxEntityDepth = 0; },
                          "&paint;", "&paint;"},
            ReferenceCase{
                "CustomWithoutTranslation",
                [](SourceView::Options& options) { options.disableEntityTranslation = true; },
                "&paint;", "&paint;"},
            ReferenceCase{
                "PredefinedWithoutTranslation",
                [](SourceView::Options& options) { options.disableEntityTranslation = true; },
                "&amp;", "&amp;"}),
        testing::Bool()),
    [](const testing::TestParamInfo<ReferencePolicyTest::ParamType>& info) {
      return std::get<0>(info.param).name + (std::get<1>(info.param) ? "_WhileTyping" : "_AtOnce");
    });

/// Without translation, a value cannot have a character that needs a reference. The namespace in
/// scope has one, and an edit in the group reads it from the tree.
TEST(SourceEntityPolicy, WithoutTranslationTheCanvasWritesNoReference) {
  SourceView::Options options;
  options.disableEntityTranslation = true;
  const std::string source =
      InSvg("<g xmlns:n=\"urn:a&amp;b\"><rect id=\"shape\" n:key=\"&lt;\"/></g>");
  SourceView view = OpenView(source, options);
  SVGElement shape = view.document().querySelector("#shape").value();
  EXPECT_THAT(shape.setAttribute("class", "a<b"), Not(Succeeds()));
  EXPECT_THAT(shape.getAttribute("class"), Eq(std::nullopt));
  EXPECT_THAT(view.sourceText(), Eq(source));
  EXPECT_THAT(shape.setAttribute("class", "ab"), Succeeds());
  EXPECT_THAT(DifferencesInNodes(view, options), IsEmpty());

  EXPECT_THAT(ApplyToPane(view, {"<rect", "<a/><rect"}), IsAccepted());
  EXPECT_THAT(DifferencesInNodes(view, options), IsEmpty());
}

/// The text of a document that already exists has references for these characters.
TEST(SourceEntityPolicy, WithoutTranslationAttachNeedsTextWithoutReferences) {
  SourceView::Options options;
  options.disableEntityTranslation = true;
  SVGDocument document;
  EXPECT_THAT(SourceView::Attach(document, options).has_value(), Eq(true));
  ASSERT_THAT(document.svgElement().setAttribute("class", "a<b"), Succeeds());
  EXPECT_THAT(SourceView::Attach(document, options).has_value(), Eq(false));
  EXPECT_THAT(SourceView::Attach(document).has_value(), Eq(true));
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
