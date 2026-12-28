/// @file
/// Edits at the edge of a draft, edits of removed and replaced elements, and edits whose steps must
/// not be visible from outside.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::AnyOf;
using testing::ElementsAre;
using testing::Eq;
using testing::IsEmpty;
using testing::Le;
using testing::Not;
using testing::StartsWith;

template <typename Param>
std::string CaseName(const testing::TestParamInfo<Param>& info) {
  return info.param.name;
}

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

SVGElement NewElement(SVGDocument& document, std::string_view tag) {
  return SVGElement::CreateElement(document, tag).value();
}

/// An edit at an exact place of the source pane. Unlike \ref TextEdit, it can insert text without
/// replacing the text around it.
struct PlacedEdit {
  std::string behind;   ///< The edit starts behind the first occurrence of this text.
  std::string removed;  ///< Text that is removed there.
  std::string typed;    ///< Text that takes its place.
};

/// Apply \p edit to the source pane of \p view.
SourceEditResult ApplyPlaced(SourceView& view, const PlacedEdit& edit,
                             bool deferDraftRetry = false) {
  const std::size_t found = view.paneText().find(edit.behind + edit.removed);
  if (found == std::string::npos) {
    ADD_FAILURE() << "\"" << edit.behind << edit.removed << "\" is not in " << view.paneText();
    return SourceEditResult{.refused = true};
  }
  const std::size_t start = found + edit.behind.size();
  return view.applyEdit(SourceEdit{
      .start = start,
      .end = start + edit.removed.size(),
      .replacement = edit.typed,
      .deferDraftRetry = deferDraftRetry,
  });
}

/// A draft that replaces no text, and an edit that touches it.
struct DraftEdgeCase {
  std::string name;
  std::string content;
  PlacedEdit draft;
  PlacedEdit edit;
  std::string pane;    ///< Content of the root element in the pane after the edit.
  PlacedEdit repair;   ///< Removes what does not parse.
  std::string result;  ///< Content of the root element after the repair.

  friend std::ostream& operator<<(std::ostream& os, const DraftEdgeCase& param) {
    return os << param.name;
  }
};

class EditAtTheEdgeOfADraftTest : public testing::TestWithParam<DraftEdgeCase> {};

TEST_P(EditAtTheEdgeOfADraftTest, KeepsTheTypedText) {
  SourceView view = OpenView(InSvg(GetParam().content));
  const std::uint64_t opened = view.document().handle()->revision();
  EXPECT_THAT(ApplyPlaced(view, GetParam().draft), IsSyntaxDraft());

  (void)ApplyPlaced(view, GetParam().edit);
  EXPECT_THAT(view.paneText(), Eq(InSvg(GetParam().pane)));
  EXPECT_TRUE(view.hasDrafts());

  EXPECT_THAT(ApplyPlaced(view, GetParam().repair), IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(InSvg(GetParam().result)));
  if (GetParam().result == GetParam().content) {
    // The text is the opened one again, so the document has no new revision.
    EXPECT_THAT(view.document().handle()->revision(), Eq(opened));
    EXPECT_THAT(DifferencesInContent(view), IsEmpty());
    EXPECT_THAT(DifferencesInNodes(view), IsEmpty());
  } else {
    EXPECT_THAT(DifferencesAfterSourceEdits(view, opened), IsEmpty());
  }
}

/// The draft holds the typed text and nothing else, so that everything outside of it can still be
/// changed.
TEST_P(EditAtTheEdgeOfADraftTest, KeepsTheRestOfTheDocumentEditable) {
  const DraftEdgeCase& param = GetParam();
  const std::string other = "<circle id=\"other\" r=\"1\"/>";
  const std::string changedOther = "<circle id=\"other\" r=\"9\"/>";
  SourceView view = OpenView(InSvg(param.content + other));
  EXPECT_THAT(ApplyPlaced(view, param.draft), IsSyntaxDraft());

  (void)ApplyPlaced(view, param.edit);

  EXPECT_THAT(view.sourceText(),
              AnyOf(Eq(InSvg(param.content + other)), Eq(InSvg(param.result + other))));
  std::size_t replacedBytes = 0;
  std::size_t draftBytes = 0;
  for (const SourceDraft& draft : view.drafts().entries()) {
    replacedBytes += draft.end - draft.start;
    draftBytes += draft.text.size();
  }
  EXPECT_THAT(replacedBytes, Le(param.edit.removed.size()));
  EXPECT_THAT(draftBytes, Le(param.draft.typed.size() + param.edit.typed.size()));

  EXPECT_THAT(Find(view.document(), "#other").setAttribute("r", "9"), Succeeds());
  EXPECT_THAT(view.paneText(), Eq(InSvg(param.pane + changedOther)));

  EXPECT_THAT(ApplyPlaced(view, param.repair), IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(InSvg(param.result + changedOther)));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Edits, EditAtTheEdgeOfADraftTest,
                         testing::Values(DraftEdgeCase{.name = "TypedInFront",
                                                       .content = "<text>ab</text>",
                                                       .draft = {">a", "", "<"},
                                                       .edit = {">a", "", "x"},
                                                       .pane = "<text>ax<b</text>",
                                                       .repair = {"ax", "<", ""},
                                                       .result = "<text>axb</text>"},
                                         DraftEdgeCase{.name = "TypedInFrontOfATagEnd",
                                                       .content = "<text>a /></text>",
                                                       .draft = {">a", "", "<"},
                                                       .edit = {">a", "", "r"},
                                                       .pane = "<text>ar< /></text>",
                                                       .repair = {">ar", "<", ""},
                                                       .result = "<text>ar /></text>"},
                                         DraftEdgeCase{.name = "TypedBehind",
                                                       .content = "<text>ab</text>",
                                                       .draft = {">a", "", "<"},
                                                       .edit = {">a<", "", "&"},
                                                       .pane = "<text>a<&b</text>",
                                                       .repair = {">a", "<&", ""},
                                                       .result = "<text>ab</text>"},
                                         DraftEdgeCase{.name = "RemovedInFront",
                                                       .content = "<text>ab</text>",
                                                       .draft = {">a", "", "<"},
                                                       .edit = {"<text>", "a", ""},
                                                       .pane = "<text><b</text>",
                                                       .repair = {"<text>", "<", ""},
                                                       .result = "<text>b</text>"},
                                         DraftEdgeCase{.name = "BrokenTextInFront",
                                                       .content = "<text>ab</text>",
                                                       .draft = {">a", "", "<"},
                                                       .edit = {">a", "", "<"},
                                                       .pane = "<text>a<<b</text>",
                                                       .repair = {">a", "<<", ""},
                                                       .result = "<text>ab</text>"},
                                         // An ampersand that starts no reference is text.
                                         DraftEdgeCase{.name = "AmpersandInFront",
                                                       .content = "<text>ab</text>",
                                                       .draft = {">a", "", "<"},
                                                       .edit = {">a", "", "&"},
                                                       .pane = "<text>a&<b</text>",
                                                       .repair = {"a&", "<", ""},
                                                       .result = "<text>a&b</text>"},
                                         DraftEdgeCase{.name = "ElementInFrontInEmptyParent",
                                                       .content = "<g id=\"g\"></g>",
                                                       .draft = {"\"g\">", "", "<"},
                                                       .edit = {"\"g\">", "", "<path/>"},
                                                       .pane = "<g id=\"g\"><path/><</g>",
                                                       .repair = {"<path/>", "<", ""},
                                                       .result = "<g id=\"g\"><path/></g>"}),
                         CaseName<DraftEdgeCase>);

/// A change of `#r` while it is in the document again after it was removed, and its removal
/// together with its parent.
struct InsertedAgainCase {
  std::string name;
  void (*change)(SourceView& view);

  friend std::ostream& operator<<(std::ostream& os, const InsertedAgainCase& param) {
    return os << param.name;
  }
};

class InsertedAgainTest : public testing::TestWithParam<InsertedAgainCase> {};

/// The text of the first removal is out of date when the element is inserted for the second time.
TEST_P(InsertedAgainTest, WritesTheCurrentAttributes) {
  SourceView view = OpenView(InSvg("<g id=\"g\"><rect id=\"r\" width=\"1\"/></g>"));
  SVGDocument& document = view.document();
  SVGElement group = Find(document, "#g");
  SVGElement rect = Find(document, "#r");
  rect.remove();
  EXPECT_THAT(group.appendChild(rect), Succeeds());

  GetParam().change(view);
  EXPECT_THAT(view.sourceText(), Eq(InSvg("")));
  EXPECT_THAT(document.svgElement().appendChild(rect), Succeeds());

  EXPECT_THAT(view.sourceText(), Eq(InSvg("<rect id=\"r\" width=\"2\"/>")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Changes, InsertedAgainTest,
    testing::Values(
        InsertedAgainCase{"OnTheCanvas",
                          [](SourceView& view) {
                            SVGDocument& document = view.document();
                            EXPECT_THAT(Find(document, "#r").setAttribute("width", "2"),
                                        Succeeds());
                            Find(document, "#g").remove();
                          }},
        InsertedAgainCase{
            "Typed",
            [](SourceView& view) {
              EXPECT_THAT(ApplyToPane(view, {"width=\"1\"", "width=\"2\""}), IsAccepted());
              EXPECT_THAT(ApplyToPane(view, {"<g id=\"g\"><rect id=\"r\" width=\"2\"/></g>", ""}),
                          IsAccepted());
            }}),
    CaseName<InsertedAgainCase>);

/// A change of the lines below `#g`, and the text of `#g` before and after it.
struct IndentedCase {
  std::string name;
  std::string before;
  Expected<void, DomError> (*change)(SourceView& view);
  std::string after;

  friend std::ostream& operator<<(std::ostream& os, const IndentedCase& param) {
    return os << param.name;
  }
};

class IndentedEditTest : public testing::TestWithParam<IndentedCase> {};

TEST_P(IndentedEditTest, KeepsTheLines) {
  SourceView view = OpenView(InSvg(GetParam().before));
  const std::uint64_t revision = view.document().handle()->revision();

  EXPECT_THAT(GetParam().change(view), Succeeds());

  EXPECT_THAT(view.sourceText(), Eq(InSvg(GetParam().after)));
  EXPECT_THAT(DifferencesFromFreshParse(view, revision), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Edits, IndentedEditTest,
    testing::Values(
        IndentedCase{
            "ReplacedByTheNextSibling",
            "<g id=\"g\">\n  <rect id=\"a\"/>\n  <rect id=\"b\"/>\n</g>",
            [](SourceView& view) {
              SVGDocument& document = view.document();
              return Find(document, "#g").replaceChild(Find(document, "#b"), Find(document, "#a"));
            },
            "<g id=\"g\">\n  <rect id=\"b\"/>\n</g>"},
        IndentedCase{"ReplacedByANewElement",
                     "<g id=\"g\">\n  <rect id=\"a\"/>\n  <rect id=\"b\"/>\n</g>",
                     [](SourceView& view) {
                       SVGDocument& document = view.document();
                       return Find(document, "#g")
                           .replaceChild(NewElement(document, "path"), Find(document, "#a"));
                     },
                     "<g id=\"g\">\n  <path/>\n  <rect id=\"b\"/>\n</g>"},
        IndentedCase{"ReplacedByReplaceElements", "<g id=\"g\">\n  <rect id=\"a\"/>\n</g>",
                     [](SourceView& view) {
                       SVGDocument& document = view.document();
                       const std::vector<SourceView::ElementReplacement> replacements{
                           {.parent = Find(document, "#g"),
                            .original = Find(document, "#a"),
                            .replacement = NewElement(document, "path")}};
                       return view.replaceElements(replacements);
                     },
                     "<g id=\"g\">\n  <path/>\n</g>"},
        IndentedCase{
            "ReplacedByNoText", "<g id=\"g\">\n  <rect id=\"a\"/>\n</g>",
            [](SourceView& view) { return Find(view.document(), "#g").setTextContent(""); },
            "<g id=\"g\"></g>"},
        IndentedCase{"InsertedWithCarriageReturns", "<g id=\"g\">\r\n  <rect/>\r\n</g>",
                     [](SourceView& view) {
                       SVGDocument& document = view.document();
                       return Find(document, "#g").appendChild(NewElement(document, "path"));
                     },
                     "<g id=\"g\">\r\n  <rect/>\r\n  <path/>\r\n</g>"}),
    CaseName<IndentedCase>);

/// The source refuses to replace an entity reference, so the parsed value must stay too.
TEST(RefusedPresentationAttribute, KeepsTheParsedValue) {
  SourceView view = OpenView("<!DOCTYPE svg [<!ENTITY c \"blue\">]>" +
                             InSvg("<rect id=\"r\" width=\"5\" height=\"5\" fill=\"&c;\"/>"));
  const ViewState before = StateOf(view);

  EXPECT_THAT(Find(view.document(), "#r").trySetPresentationAttribute("fill", "red"),
              ParseErrorIs(testing::_));

  EXPECT_THAT(StateOf(view), Eq(before));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
}

/// Text that the source refuses must not reach the text that is drawn.
TEST(RefusedText, IsNotAppended) {
  SourceView view = OpenView(InSvg("<text id=\"t\">ab</text>"));
  EXPECT_THAT(ApplyPlaced(view, {"ab", "", "<"}), IsSyntaxDraft());
  const ViewState before = StateOf(view);

  Find(view.document(), "#t").cast<SVGTextElement>().appendText("!");

  EXPECT_THAT(StateOf(view), Eq(before));
  EXPECT_THAT(DifferencesInContent(view), ElementsAre(StartsWith("open draft: ")));
}

struct PastedCase {
  std::string name;
  std::string pasted;

  friend std::ostream& operator<<(std::ostream& os, const PastedCase& param) {
    return os << param.name;
  }
};

/// The second parameter tells whether there is a draft elsewhere.
class PastedElementTest : public testing::TestWithParam<std::tuple<PastedCase, bool>> {};

TEST_P(PastedElementTest, RaisesTheRevisionOnce) {
  const auto& [param, withDraft] = GetParam();
  SourceView view = OpenView(InSvg("<text>ab</text><g id=\"g\"></g>"));
  if (withDraft) {
    EXPECT_THAT(ApplyPlaced(view, {">a", "", "<"}), IsSyntaxDraft());
  }
  const std::uint64_t revision = view.document().handle()->revision();
  const std::uint64_t version = view.sourceVersion();

  EXPECT_THAT(ApplyPlaced(view, {"\"g\">", "", param.pasted}), IsAccepted());

  EXPECT_THAT(view.document().handle()->revision() - revision, Eq(1u));
  EXPECT_THAT(view.sourceVersion() - version, Eq(1u));
}

INSTANTIATE_TEST_SUITE_P(
    Elements, PastedElementTest,
    testing::Combine(
        testing::Values(PastedCase{"NoAttribute", "<rect/>"},
                        PastedCase{"ThreeAttributes", "<rect x=\"1\" y=\"2\" width=\"3\"/>"},
                        PastedCase{"AttributesInChildren", "<g id=\"h\"><rect x=\"1\"/></g>"}),
        testing::Bool()),
    [](const testing::TestParamInfo<PastedElementTest::ParamType>& info) {
      return std::get<0>(info.param).name + (std::get<1>(info.param) ? "_WithDraft" : "_Clean");
    });

struct NamespaceCase {
  std::string name;
  std::string declaration;

  friend std::ostream& operator<<(std::ostream& os, const NamespaceCase& param) {
    return os << param.name;
  }
};

class EscapedNamespaceTest : public testing::TestWithParam<NamespaceCase> {};

TEST_P(EscapedNamespaceTest, AllowsEditsBelowIt) {
  SourceView view =
      OpenView(InSvg("<g " + GetParam().declaration + "><g id=\"inner\"><rect x=\"1\"/></g></g>"));

  EXPECT_THAT(ApplyToPane(view, {"x=\"1\"", "x=\"2\""}, /*allowFullDocumentReparse=*/false),
              IsAccepted());

  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Names, EscapedNamespaceTest,
                         testing::Values(NamespaceCase{"Ampersand", "xmlns:p=\"a&amp;b\""},
                                         NamespaceCase{"LessThan", "xmlns:p=\"a&lt;b\""},
                                         NamespaceCase{"Quote", "xmlns:p='a\"b'"}),
                         CaseName<NamespaceCase>);

struct LimitDraftCase {
  std::string name;
  Expected<void, DomError> (*change)(SVGDocument& document);

  friend std::ostream& operator<<(std::ostream& os, const LimitDraftCase& param) {
    return os << param.name;
  }
};

class CanvasEditOfALimitDraftTest : public testing::TestWithParam<LimitDraftCase> {};

/// Text over a limit is typed text like any other draft. A canvas edit must not delete it.
TEST_P(CanvasEditOfALimitDraftTest, IsRefused) {
  const std::string source = InSvg("<rect id=\"r\" x=\"1\"/>");
  SourceView::Options options;
  options.maximumSourceSize = source.size() + 4;
  SourceView view = OpenView(source, options);
  const std::string longValue(200, '2');
  EXPECT_THAT(ApplyToPane(view, {"x=\"1\"", "x=\"" + longValue + "\""}), IsLimitDraft());
  const ViewState before = StateOf(view);

  EXPECT_THAT(GetParam().change(view.document()), Not(Succeeds()));

  EXPECT_THAT(StateOf(view), Eq(before));
  EXPECT_TRUE(view.hasLimitError());
  if (HasFailure()) {
    return;  // The rest needs the element and its long value.
  }

  // Taking the long value back gives the opened text, and the same change works then.
  EXPECT_THAT(ApplyToPane(view, {"x=\"" + longValue + "\"", "x=\"1\""}), IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(source));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
  EXPECT_THAT(GetParam().change(view.document()), Succeeds());
  EXPECT_THAT(DifferencesFromFreshParse(view, before.revision, options), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Changes, CanvasEditOfALimitDraftTest,
    testing::Values(LimitDraftCase{"SetAttribute",
                                   [](SVGDocument& document) {
                                     return Find(document, "#r").setAttribute("x", "3");
                                   }},
                    LimitDraftCase{"RemoveElement",
                                   [](SVGDocument& document) {
                                     return document.svgElement().removeChild(Find(document, "#r"));
                                   }}),
    CaseName<LimitDraftCase>);

/// A view with the draft `<!--` that would parse now, because its end was typed without trying the
/// draft again.
SourceView ViewWithRepairedDraft() {
  SourceView view = OpenView(InSvg("<g id=\"p\">one<rect/>two</g><g id=\"g\"></g>"));
  EXPECT_THAT(ApplyPlaced(view, {"one", "", "<!--"}), IsSyntaxDraft());
  EXPECT_THAT(ApplyPlaced(view, {"two", "", "-->"}, /*deferDraftRetry=*/true), IsAccepted());
  EXPECT_TRUE(view.hasDrafts());
  return view;
}

/// The draft is in front of the pasted element. Accepting it in the middle of the paste would move
/// the place where the paste writes its text.
TEST(DraftRetry, WaitsUntilAPasteIsDone) {
  ASSERT_THAT(ViewWithRepairedDraft().retryDrafts(), Eq(1u)) << "The draft must parse now";
  SourceView view = ViewWithRepairedDraft();

  EXPECT_THAT(ApplyPlaced(view, {"\"g\">", "", "<rect x=\"1\"/>"}), IsAccepted());

  EXPECT_THAT(view.paneText(), Eq(InSvg("<g id=\"p\">one<!--<rect/>two--></g>"
                                        "<g id=\"g\"><rect x=\"1\"/></g>")));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

}  // namespace
}  // namespace donner::svg::source
