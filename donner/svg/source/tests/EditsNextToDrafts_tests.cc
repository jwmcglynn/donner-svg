/// @file
/// Edits of a document while a part of the source pane is not accepted.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::AnyOf;
using testing::Eq;
using testing::IsEmpty;
using testing::Not;
using testing::Optional;

std::string CaseName(const auto& info) {
  return info.param.name;
}

template <typename Param>
std::string PairName(const testing::TestParamInfo<Param>& info) {
  return std::get<0>(info.param).name + "_" + std::get<1>(info.param).name;
}

std::string Source() {
  return InSvg(
      "<g id=\"p\" k=\"v\"><rect id=\"a\" x=\"1\" y=\"2\"/>mid<circle id=\"b\" r=\"3\"/></g>"
      "<text id=\"t\" class=\"c\">hi</text>");
}

struct DraftCase {
  std::string name;
  TextEdit typed;

  friend std::ostream& operator<<(std::ostream& os, const DraftCase& param) {
    return os << param.name;
  }
};

const std::vector<DraftCase>& Drafts() {
  static const std::vector<DraftCase> kDrafts = {
      {"TagEndRemoved", {"y=\"2\"/>", "y=\"2\">"}},
      {"MalformedTagEnd", {"y=\"2\"/>", "y=\"2\" foo/>"}},
      {"QuoteRemoved", {"x=\"1\" y", "x=\"1 y"}},
      {"TagSplitInTwoOpeningTags", {"x=\"1\" y", "x=\"1\"><g y"}},
      {"TagBecomesInstruction", {"<rect id", "<?rect id"}},
      {"UnclosedTagBeforeElement", {"<rect id", "<b><rect id"}},
      {"ElementReplacedByUnclosedTag", {"<rect id=\"a\" x=\"1\" y=\"2\"/>", "<b>"}},
      {"ElementReplacedByCommentStart", {"<rect id=\"a\" x=\"1\" y=\"2\"/>", "<!--"}},
      {"TextReplacedByCommentStart", {"mid", "<!--"}},
      {"UnclosedTagInText", {"hi", "one<tspan"}},
      {"BrokenClosingTag", {"</g>", "</h>"}},
      {"ExtraOpeningTag", {"</g>", "<g></g>"}},
      {"DoctypeWithoutSubsetEnd", {"<svg", "<!DOCTYPE svg [<!ENTITY e \"q\"><svg"}},
      {"DoctypeWithoutEnd", {"<svg", "<!DOCTYPE svg <svg"}},
      {"DoctypeWithOpenValue", {"<svg", "<!DOCTYPE svg [<!ENTITY e \"q<svg"}},
      {"DoctypeWithOpenIdentifier", {"<svg", "<!DOCTYPE svg SYSTEM \"q<svg"}},
  };
  return kDrafts;
}

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

SVGElement NewElement(SVGDocument& document) {
  return SVGElement::CreateElement(document, "path").value();
}

struct CanvasEdit {
  std::string name;
  Expected<void, DomError> (*apply)(SVGDocument& document);
  /// False if the function that changes the document returns nothing.
  bool reportsRefusal = true;

  friend std::ostream& operator<<(std::ostream& os, const CanvasEdit& param) {
    return os << param.name;
  }
};

const std::vector<CanvasEdit>& CanvasEdits() {
  using Result = Expected<void, DomError>;
  static const std::vector<CanvasEdit> kEdits = {
      {"SetAttribute",
       [](SVGDocument& d) -> Result { return Find(d, "#a").setAttribute("x", "9"); }},
      {"SetNewAttribute",
       [](SVGDocument& d) -> Result { return Find(d, "#a").setAttribute("width", "9"); }},
      {"RemoveAttribute",
       [](SVGDocument& d) -> Result {
         Find(d, "#a").removeAttribute("x");
         return {};
       },
       /*reportsRefusal=*/false},
      {"InsertChild",
       [](SVGDocument& d) -> Result { return Find(d, "#a").appendChild(NewElement(d)); }},
      {"InsertBefore",
       [](SVGDocument& d) -> Result {
         return Find(d, "#p").insertBefore(NewElement(d), Find(d, "#a"));
       }},
      {"Remove", [](SVGDocument& d) -> Result { return Find(d, "#p").removeChild(Find(d, "#a")); }},
      {"MoveBack",
       [](SVGDocument& d) -> Result { return Find(d, "#p").appendChild(Find(d, "#a")); }},
      {"SetNeighborAttribute",
       [](SVGDocument& d) -> Result { return Find(d, "#b").setAttribute("r", "9"); }},
      {"RemoveNeighbor",
       [](SVGDocument& d) -> Result { return Find(d, "#p").removeChild(Find(d, "#b")); }},
      {"InsertBeforeNeighbor",
       [](SVGDocument& d) -> Result {
         return Find(d, "#p").insertBefore(NewElement(d), Find(d, "#b"));
       }},
      {"MoveNeighborOut",
       [](SVGDocument& d) -> Result {
         return d.svgElement().insertBefore(Find(d, "#b"), Find(d, "#p"));
       }},
      {"SetParentAttribute",
       [](SVGDocument& d) -> Result { return Find(d, "#p").setAttribute("k", "w"); }},
      {"AppendToParent",
       [](SVGDocument& d) -> Result { return Find(d, "#p").appendChild(NewElement(d)); }},
      {"RemoveParent",
       [](SVGDocument& d) -> Result { return d.svgElement().removeChild(Find(d, "#p")); }},
      {"SetText", [](SVGDocument& d) -> Result { return Find(d, "#t").setTextContent("new"); }},
      {"SetAttributeOfText",
       [](SVGDocument& d) -> Result { return Find(d, "#t").setAttribute("class", "e"); }},
      {"RemoveText",
       [](SVGDocument& d) -> Result { return d.svgElement().removeChild(Find(d, "#t")); }},
  };
  return kEdits;
}

using DraftCanvasEdit = std::tuple<DraftCase, CanvasEdit>;

class CanvasEditNextToDraftTest : public testing::TestWithParam<DraftCanvasEdit> {
protected:
  static const TextEdit& typed() { return std::get<0>(GetParam()).typed; }
  static const CanvasEdit& canvasEdit() { return std::get<1>(GetParam()); }
};

/// The canvas edit is refused as a whole, or it gives the document that it gives without a draft
/// and leaves the typed text alone.
TEST_P(CanvasEditNextToDraftTest, ChangesItsOwnBytesOrNothing) {
  SourceView clean = OpenView(Source());
  EXPECT_THAT(canvasEdit().apply(clean.document()), Succeeds());
  const std::string cleanSource(clean.sourceText());

  SourceView view = OpenView(Source());
  ASSERT_THAT(ApplyToPane(view, typed()), IsSyntaxDraft());
  const ViewState before = StateOf(view);
  const Expected<void, DomError> result = canvasEdit().apply(view.document());

  if (view.paneText() == before.paneText) {
    // A new element that is not inserted raises the revision too.
    ViewState after = StateOf(view);
    after.revision = before.revision;
    EXPECT_THAT(after, Eq(before));
    if (canvasEdit().reportsRefusal) {
      EXPECT_THAT(result, Not(Succeeds()));
    }
    return;
  }
  EXPECT_THAT(result, Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(cleanSource));
  EXPECT_THAT(DescribeRanges(view), Eq(DescribeRanges(clean)));
  EXPECT_THAT(view.paneText(), Eq(ApplyToText(cleanSource, typed())));

  EXPECT_THAT(ApplyToPane(view, {typed().replacement, typed().needle}), IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(cleanSource));
  EXPECT_THAT(DifferencesFromFreshParse(view, before.revision), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(All, CanvasEditNextToDraftTest,
                         testing::Combine(testing::ValuesIn(Drafts()),
                                          testing::ValuesIn(CanvasEdits())),
                         &PairName<DraftCanvasEdit>);

/// These drafts take in the elements behind them, so most of the edits are refused.
INSTANTIATE_TEST_SUITE_P(
    OpenMarkupInDoctype, CanvasEditNextToDraftTest,
    testing::Combine(testing::Values(DraftCase{"Comment", {"<svg", "<!DOCTYPE svg [<!--q<svg"}},
                                     DraftCase{"ProcessingInstruction",
                                               {"<svg", "<!DOCTYPE svg [<?q <svg"}}),
                     testing::ValuesIn(CanvasEdits())),
    &PairName<DraftCanvasEdit>);

class DraftTest : public testing::TestWithParam<DraftCase> {};

/// The draft is outside the bytes of this element, so there is no reason to refuse the edit.
TEST_P(DraftTest, AllowsACanvasEditElsewhere) {
  const std::string other = "<ellipse id=\"o\" rx=\"1\"/>";
  SourceView view = OpenView(ApplyToText(Source(), {"<g id=\"p\"", other + "<g id=\"p\""}));
  ASSERT_THAT(ApplyToPane(view, GetParam().typed), IsSyntaxDraft());
  EXPECT_THAT(Find(view.document(), "#o").setAttribute("rx", "9"), Succeeds());
  EXPECT_THAT(Find(view.document(), "#o").getAttribute("rx"), Optional(Eq("9")));
}

struct SourceEditCase {
  std::string name;
  TextEdit edit;

  friend std::ostream& operator<<(std::ostream& os, const SourceEditCase& param) {
    return os << param.name;
  }
};

using DraftSourceEdit = std::tuple<DraftCase, SourceEditCase>;

class SourceEditNextToDraftTest : public testing::TestWithParam<DraftSourceEdit> {};

/// Typing somewhere else never takes back what was typed before.
TEST_P(SourceEditNextToDraftTest, KeepsBothTexts) {
  const TextEdit& typed = std::get<0>(GetParam()).typed;
  const TextEdit& edit = std::get<1>(GetParam()).edit;
  SourceView view = OpenView(Source());
  ASSERT_THAT(ApplyToPane(view, typed), IsSyntaxDraft());
  (void)ApplyToPane(view, edit);

  const std::string both = ApplyToText(ApplyToText(Source(), typed), edit);
  EXPECT_THAT(view.paneText(), Eq(both));
  EXPECT_THAT(view.sourceText(), AnyOf(Eq(Source()), Eq(ApplyToText(Source(), edit))));

  EXPECT_THAT(ApplyToPane(view, {typed.replacement, typed.needle}), IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(ApplyToText(Source(), edit)));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    All, SourceEditNextToDraftTest,
    testing::Combine(
        testing::ValuesIn(Drafts()),
        testing::Values(SourceEditCase{"ParentAttribute", {"k=\"v\"", "k=\"w\""}},
                        SourceEditCase{"NewParentAttribute", {"id=\"p\"", "id=\"p\" l=\"1\""}},
                        SourceEditCase{"TextAttribute", {"class=\"c\"", "class=\"e\""}},
                        SourceEditCase{"NeighborAttribute", {"r=\"3\"", "r=\"9\""}},
                        SourceEditCase{"RootAttribute", {"<svg ", "<svg width=\"5\" "}})),
    &PairName<DraftSourceEdit>);

INSTANTIATE_TEST_SUITE_P(All, DraftTest, testing::ValuesIn(Drafts()),
                         CaseName<testing::TestParamInfo<DraftCase>>);

/// An edit that the document accepts, but that ends or replaces an element.
struct SplitCase {
  std::string name;
  std::string content;
  std::vector<TextEdit> edits;

  friend std::ostream& operator<<(std::ostream& os, const SplitCase& param) {
    return os << param.name;
  }
};

const std::vector<SplitCase>& Splits() {
  static const std::vector<SplitCase> kSplits = {
      {"InValue", "<rect id=\"a\" x=\"1\" y=\"2\"/>", {{"x=\"1\"", "x=\"1\"/><rect x=\"3\""}}},
      {"WithContent",
       "<text id=\"a\" x=\"1\" y=\"2\">hi</text><g x=\"3\"/>",
       {{"x=\"1\" ", "x=\"1\"/><text "}}},
      {"InTagName", "<circle id=\"a\"/>", {{"<circle", "<circle/><circle"}}},
      {"Instruction", "<rect id=\"a\" x=\"1\"/>", {{"<rect id=\"a\" x=\"1\"/>", "<?rect x?>"}}},
      {"Comment",
       "<rect id=\"a\" x=\"1\"/>",
       {{"<rect id=\"a\" x=\"1\"/>", "<!--<rect id=\"a\" x=\"1\"/>-->"}}},
      {"TagEndTypedAgain",
       "<rect id=\"a\"/><circle/>",
       {{"id=\"a\"/>", "id=\"a\" x=\"1\"/>"}, {"<rect", "<rect "}}},
      {"QuoteRemovedAndTypedAgain",
       "<rect id=\"a\" x=\"1\"/><rect class=\"2>\"/>",
       {{"x=\"1\"", "x=\"1"}, {"x=\"1", "x=\"1\""}}},
      {"TextBrokenThenElementAdded",
       "<g id=\"a\"><a>old</a></g>",
       {{"old", "one<d"}, {"one<d", "old"}, {"<a>", "<a/><a>"}}},
  };
  return kSplits;
}

struct HandleEdit {
  std::string name;
  void (*apply)(SVGElement element);

  friend std::ostream& operator<<(std::ostream& os, const HandleEdit& param) {
    return os << param.name;
  }
};

using SplitHandleEdit = std::tuple<SplitCase, HandleEdit>;

class EditAfterSplitTest : public testing::TestWithParam<SplitHandleEdit> {};

/// A handle from before the edits changes its own element in the source, or nothing if that
/// element is gone.
TEST_P(EditAfterSplitTest, ThroughAnOldHandleKeepsTheNeighbors) {
  const auto& [split, edit] = GetParam();
  SourceView view = OpenView(InSvg(split.content));
  const SVGElement element = Find(view.document(), "#a");
  for (const TextEdit& typed : split.edits) {
    (void)ApplyToPane(view, typed);
  }
  ASSERT_THAT(view.drafts().entries(), IsEmpty());
  const std::string source(view.sourceText());
  const bool attached = view.nodeRange(element).has_value();

  edit.apply(element);

  if (attached) {
    EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
  } else {
    EXPECT_THAT(view.sourceText(), Eq(source));
  }
}

INSTANTIATE_TEST_SUITE_P(
    All, EditAfterSplitTest,
    testing::Combine(
        testing::ValuesIn(Splits()),
        testing::Values(HandleEdit{"SetAttribute",
                                   [](SVGElement element) {
                                     EXPECT_THAT(element.setAttribute("id", "z"), Succeeds());
                                   }},
                        HandleEdit{"SetNewAttribute",
                                   [](SVGElement element) {
                                     EXPECT_THAT(element.setAttribute("height", "7"), Succeeds());
                                   }},
                        HandleEdit{"RemoveAttribute",
                                   [](SVGElement element) { element.removeAttribute("id"); }},
                        HandleEdit{"Remove", [](SVGElement element) { element.remove(); }})),
    &PairName<SplitHandleEdit>);

/// Issue #3494: the new element is in the document at once. The repair restores the accepted text
/// of the group, so it changes nothing in the document.
TEST(EditsNextToDrafts, OnlyTheEditOfTheParentRaisesTheRevision) {
  SourceView view = OpenView(InSvg("<g>x</g>"));
  const std::uint64_t opened = view.document().handle()->revision();
  EXPECT_THAT(ApplyToPane(view, {"x</g>", "x<</g>"}), IsSyntaxDraft());
  EXPECT_THAT(view.document().handle()->revision(), Eq(opened));

  EXPECT_THAT(ApplyToPane(view, {"</svg>", "<rect/></svg>"}), IsAccepted());
  const std::uint64_t edited = view.document().handle()->revision();
  EXPECT_THAT(edited, testing::Gt(opened));
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<g>x</g><rect/>")));
  EXPECT_THAT(DifferencesInNodes(view), IsEmpty());

  EXPECT_THAT(ApplyToPane(view, {"x<</g>", "x</g>"}), IsAccepted());
  EXPECT_THAT(view.document().handle()->revision(), Eq(edited));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, opened), IsEmpty());
}

TEST(EditsNextToDrafts, RemovalAfterAQuoteIsTypedAgainKeepsTheNeighbor) {
  SourceView view = OpenView(InSvg("<rect id=\"a\" x=\"1\"/><rect class=\"2>\"/>"));
  EXPECT_THAT(ApplyToPane(view, {"x=\"1\"", "x=\"1"}), IsSyntaxDraft());
  EXPECT_THAT(ApplyToPane(view, {"x=\"1", "x=\"1\""}), IsAccepted());
  Find(view.document(), "#a").remove();
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<rect class=\"2>\"/>")));
}

/// Accepted text between two drafts, which is removed.
struct BetweenCase {
  std::string name;
  std::string front;
  std::string between;
  std::string back;
  bool onCanvas = false;  ///< Whether the element `#e` is removed on the canvas.

  friend std::ostream& operator<<(std::ostream& os, const BetweenCase& param) {
    return os << param.name;
  }
};

/// An edit of `<<`, the text of both drafts.
struct JoinedEdit {
  std::string name;
  std::size_t start = 0;
  std::size_t length = 0;
  std::string text;
  std::string expected;

  friend std::ostream& operator<<(std::ostream& os, const JoinedEdit& param) {
    return os << param.name;
  }
};

using JoinedParam = std::tuple<BetweenCase, JoinedEdit>;

class DraftsWithoutTextBetweenTest : public testing::TestWithParam<JoinedParam> {
protected:
  static const BetweenCase& between() { return std::get<0>(GetParam()); }

  /// The whole text with \p content between the unchanged ends.
  static std::string textWith(const std::string& content) {
    return InSvg(between().front + content + between().back);
  }

  /// Replace \p length bytes at \p start of the content.
  SourceEditResult replace(std::size_t start, std::size_t length, const std::string& text) {
    const std::size_t offset = textWith("|").find('|') + start;
    return view_.applyEdit(
        SourceEdit{.start = offset, .end = offset + length, .replacement = text});
  }

  SourceView view_ = OpenView(textWith(between().between));
};

TEST_P(DraftsWithoutTextBetweenTest, AreOneDraft) {
  const auto& [removal, edit] = GetParam();
  EXPECT_THAT(replace(0, 0, "<"), IsSyntaxDraft());
  EXPECT_THAT(replace(1 + removal.between.size(), 0, "<"), IsSyntaxDraft());
  ASSERT_THAT(view_.drafts().entries(), testing::SizeIs(2));
  if (removal.onCanvas) {
    Find(view_.document(), "#e").remove();
  } else {
    (void)replace(1, removal.between.size(), "");
  }
  EXPECT_THAT(view_.paneText(), Eq(textWith("<<")));
  EXPECT_THAT(view_.sourceText(), Eq(textWith("")));
  EXPECT_THAT(view_.drafts().entries(), testing::SizeIs(1));

  (void)replace(edit.start, edit.length, edit.text);
  EXPECT_THAT(view_.paneText(), Eq(textWith(edit.expected)));

  EXPECT_THAT(replace(0, edit.expected.size(), ""), IsAccepted());
  EXPECT_THAT(view_.sourceText(), Eq(textWith("")));
  EXPECT_THAT(DifferencesFromFreshParse(view_, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    All, DraftsWithoutTextBetweenTest,
    testing::Combine(testing::Values(BetweenCase{"TextTyped", "<text>a", "q", "b</text>"},
                                     BetweenCase{"ElementTyped", "<g>", "<rect id=\"e\"/>", "</g>"},
                                     BetweenCase{"ElementOnCanvas", "<g>", "<rect id=\"e\"/>",
                                                 "</g>", true}),
                     testing::Values(JoinedEdit{"FirstRemoved", 0, 1, "", "<"},
                                     JoinedEdit{"SecondRemoved", 1, 1, "", "<"},
                                     JoinedEdit{"TextBetween", 1, 0, "c", "<c<"},
                                     JoinedEdit{"SameTextBetween", 1, 0, "<", "<<<"},
                                     JoinedEdit{"TextInFront", 0, 0, "c", "c<<"},
                                     JoinedEdit{"TextBehind", 2, 0, "c", "<<c"})),
    &PairName<JoinedParam>);

struct RetryCase {
  std::string name;
  std::string prolog;
  std::size_t nodes = 0;  ///< Number of nodes before the edits, and the limit.
  TextEdit typed;

  friend std::ostream& operator<<(std::ostream& os, const RetryCase& param) {
    return os << param.name;
  }
};

class CanvasEditRepairsDraftTest : public testing::TestWithParam<RetryCase> {};

/// Removing an element makes room for an element that was typed before. The document accepts that
/// element then, but stays the document that the caller is changing.
TEST_P(CanvasEditRepairsDraftTest, KeepsTheDocument) {
  SourceView::Options options;
  options.parseOptions.maximumTreeNodes = GetParam().nodes;
  SourceView view = OpenView(
      GetParam().prolog + InSvg("<g id=\"g\"/><rect id=\"old\"/><circle id=\"other\"/>"), options);
  const SVGElement other = Find(view.document(), "#other");
  const SVGElement old = Find(view.document(), "#old");
  EXPECT_THAT(ApplyToPane(view, GetParam().typed), IsLimitDraft());

  EXPECT_THAT(view.document().svgElement().removeChild(old), Succeeds());

  EXPECT_THAT(view.drafts().entries(), IsEmpty());
  EXPECT_THAT(view.sourceText(), testing::HasSubstr(GetParam().typed.replacement));
  EXPECT_THAT(view.document().querySelector("#other"), Optional(IsElement(other)));
  EXPECT_THAT(SVGElement(other).setAttribute("r", "7"), Succeeds());
  EXPECT_THAT(view.sourceText(), testing::HasSubstr("r=\"7\""));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0, options), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Documents, CanvasEditRepairsDraftTest,
    testing::Values(RetryCase{"Plain", "", 4, {"<g id=\"g\"/>", "<g id=\"g\"><a/></g>"}},
                    RetryCase{"WithDoctype",
                              "<!DOCTYPE svg [<!ENTITY e \"f\">]>",
                              5,
                              {"<g id=\"g\"/>", "<g id=\"g\"><a/></g>"}},
                    RetryCase{"RootTag",
                              "",
                              4,
                              {"svg\"><g id=\"g\"/>", "svg\" width=\"9\"><a/><g id=\"g\"/>"}}),
    CaseName<testing::TestParamInfo<RetryCase>>);

}  // namespace
}  // namespace donner::svg::source
