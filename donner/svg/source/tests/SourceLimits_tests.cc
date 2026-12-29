/// @file
/// Resource limits for edits of an open document: an edit is accepted if and only if its result
/// could be opened with the same limits. A value over the budget for parsed values does not stop a
/// text from opening, so it does not stop an edit either.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/Length.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/ParseResult.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/RcString.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/svg/SVGAElement.h"
#include "donner/svg/SVGCircleElement.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/components/DescriptiveTextComponent.h"
#include "donner/svg/components/DocumentResourceFamilyBudget.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/components/text/TextComponent.h"
#include "donner/svg/properties/PropertyRegistry.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"
#include "donner/svg/tests/DocumentParityCheck.h"

namespace donner::svg::source {
namespace {

using testing::AllOf;
using testing::Eq;
using testing::Field;
using testing::Gt;
using testing::IsEmpty;
using testing::Not;
using testing::Optional;
using testing::SizeIs;

std::string CaseName(const auto& info) {
  return info.param.name;
}

/// Matches a result without a message for the user.
MATCHER(HasNoDiagnostic, "") {
  return !arg.diagnostic.has_value();
}

/// The limit that a case is about.
enum class Limit {
  Nodes,
  Depth,
  AttributesOfAnElement,
  AllAttributes,
};

SourceView::Options OptionsWith(Limit limit, std::size_t value) {
  SourceView::Options options;
  switch (limit) {
    case Limit::Nodes: options.parseOptions.maximumTreeNodes = value; break;
    case Limit::Depth: options.parseOptions.maximumTreeDepth = value; break;
    case Limit::AttributesOfAnElement: options.maxAttributesPerElement = value; break;
    case Limit::AllAttributes: options.maxTotalAttributes = value; break;
  }
  return options;
}

SourceView OpenAt(std::string_view text, Limit limit, std::size_t value) {
  return OpenView(text, OptionsWith(limit, value));
}

bool OpensAt(std::string_view text, Limit limit, std::size_t value) {
  return !OpenError(text, OptionsWith(limit, value)).has_value();
}

/// The smallest value of \p limit with which \p text opens.
std::size_t SmallestLimit(std::string_view text, Limit limit) {
  std::size_t tooSmall = 0;
  std::size_t enough = 1;
  while (!OpensAt(text, limit, enough)) {
    tooSmall = enough;
    enough *= 2;
    if (enough > (std::size_t{1} << 24)) {
      ADD_FAILURE() << "The text does not open: " << text;
      return enough;
    }
  }
  while (enough - tooSmall > 1) {
    const std::size_t middle = tooSmall + (enough - tooSmall) / 2;
    (OpensAt(text, limit, middle) ? enough : tooSmall) = middle;
  }
  return enough;
}

struct GrowthCase {
  std::string name;
  Limit limit = Limit::Nodes;
  std::string content;
  /// The last edit reaches the limit. Those before it do not.
  std::vector<TextEdit> edits;

  friend std::ostream& operator<<(std::ostream& os, const GrowthCase& param) {
    return os << param.name;
  }
};

class SourceEditLimitTest : public testing::TestWithParam<GrowthCase> {
protected:
  /// The text after all edits.
  std::string result() const {
    std::string text = InSvg(GetParam().content);
    for (const TextEdit& edit : GetParam().edits) {
      text = ApplyToText(text, edit);
    }
    return text;
  }

  /// Open the document with \p value as limit and apply all edits but the last one.
  SourceView openBeforeLastEdit(std::size_t value) const {
    SourceView view = OpenAt(InSvg(GetParam().content), GetParam().limit, value);
    for (std::size_t i = 0; i + 1 < GetParam().edits.size(); ++i) {
      EXPECT_THAT(ApplyToPane(view, GetParam().edits[i]), IsAccepted()) << "edit " << i;
    }
    return view;
  }
};

TEST_P(SourceEditLimitTest, AcceptsAnEditAtTheLimit) {
  const std::size_t limit = SmallestLimit(result(), GetParam().limit);
  SCOPED_TRACE(testing::Message() << "limit " << limit);
  SourceView view = openBeforeLastEdit(limit);
  EXPECT_THAT(ApplyToPane(view, GetParam().edits.back()), IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(result()));
}

TEST_P(SourceEditLimitTest, KeepsAnEditOverTheLimitAsADraft) {
  const std::size_t limit = SmallestLimit(result(), GetParam().limit) - 1;
  SCOPED_TRACE(testing::Message() << "limit " << limit);
  ASSERT_TRUE(OpensAt(InSvg(GetParam().content), GetParam().limit, limit));
  SourceView view = openBeforeLastEdit(limit);
  const ViewState before = StateOf(view);

  EXPECT_THAT(ApplyToPane(view, GetParam().edits.back()), IsLimitDraft());

  EXPECT_TRUE(view.hasLimitError());
  EXPECT_THAT(view.paneText(), Eq(result()));
  ViewState after = StateOf(view);
  after.paneText = before.paneText;
  EXPECT_THAT(after, Eq(before));
}

INSTANTIATE_TEST_SUITE_P(
    Nodes, SourceEditLimitTest,
    testing::Values(
        GrowthCase{"NodesNewElement", Limit::Nodes, "<g/>", {{"<g/>", "<g/><rect/>"}}},
        GrowthCase{"NodesNewChildOfSelfClosing", Limit::Nodes, "<g/>", {{"<g/>", "<g><a/></g>"}}},
        GrowthCase{"NodesContentTypedWithTheTagEnd",
                   Limit::Nodes,
                   "<g/>",
                   {{"/>", " id=\"n\"><a/><a/></g>"}}},
        GrowthCase{"NodesSeveralEdits",
                   Limit::Nodes,
                   "<g/>",
                   {{"<g/>", "<g/><a/>"}, {"<a/>", "<a/><a/>"}, {"<a/>", "<a><a/></a>"}}},
        GrowthCase{"NodesReplacedElementAndOneMore",
                   Limit::Nodes,
                   "<g><rect/><circle/></g>",
                   {{"<rect/>", "<path/>"}, {"<path/>", "<rect/>"}, {"<rect/>", "<a/><a/>"}}}),
    CaseName<testing::TestParamInfo<GrowthCase>>);

INSTANTIATE_TEST_SUITE_P(
    Depth, SourceEditLimitTest,
    testing::Values(
        GrowthCase{"DepthNewChild", Limit::Depth, "<g><g/></g>", {{"<g/>", "<g><a/></g>"}}},
        GrowthCase{
            "DepthNewParent", Limit::Depth, "<g><g/></g>", {{"<g><g/></g>", "<g><g><g/></g></g>"}}},
        GrowthCase{
            "DepthSeveralLevels", Limit::Depth, "<g/>", {{"<g/>", "<g><a><a><a/></a></a></g>"}}},
        GrowthCase{
            "DepthContentTypedWithTheTagEnd", Limit::Depth, "<g/>", {{"/>", "><a><a/></a></g>"}}},
        GrowthCase{"DepthSeveralEdits",
                   Limit::Depth,
                   "<g id=\"g\"/>",
                   {{"<g id=\"g\"/>", "<g><a/></g>"}, {"<a/>", "<a><path/></a>"}}}),
    CaseName<testing::TestParamInfo<GrowthCase>>);

INSTANTIATE_TEST_SUITE_P(Attributes, SourceEditLimitTest,
                         testing::Values(GrowthCase{"OneMoreInAnElement",
                                                    Limit::AttributesOfAnElement,
                                                    "<g a=\"1\" b=\"2\"/>",
                                                    {{"b=\"2\"", "b=\"2\" c=\"3\""}}},
                                         GrowthCase{"NewElementWithMore",
                                                    Limit::AttributesOfAnElement,
                                                    "<g/>",
                                                    {{"<g/>", "<g/><a b=\"1\" c=\"2\"/>"}}},
                                         GrowthCase{"MoreInTheRoot",
                                                    Limit::AttributesOfAnElement,
                                                    "<g/>",
                                                    {{"<svg ", "<svg a=\"1\" b=\"2\" "}}},
                                         GrowthCase{"OneMoreInAll",
                                                    Limit::AllAttributes,
                                                    "<g a=\"1\"/>",
                                                    {{"/>", " b=\"2\"/>"}}},
                                         GrowthCase{"NewElementAndOneMoreInAll",
                                                    Limit::AllAttributes,
                                                    "<g a=\"1\"/>",
                                                    {{"/>", "/><a b=\"2\"/>"}}},
                                         GrowthCase{"RepeatedAndOneMoreInAll",
                                                    Limit::AllAttributes,
                                                    "<g a=\"1\" a=\"2\"/>",
                                                    {{"/>", " a=\"3\"/>"}, {"/>", " b=\"4\"/>"}}}),
                         CaseName<testing::TestParamInfo<GrowthCase>>);

/// Comments, instructions and text count for an edit as they do when a file is opened (#3502).
INSTANTIATE_TEST_SUITE_P(OtherNodes, SourceEditLimitTest,
                         testing::Values(GrowthCase{"ElementNextToOtherNodes",
                                                    Limit::Nodes,
                                                    "<!--a-->t<?p d?><!--b-->t<g/>",
                                                    {{"<g/>", "<g/><rect/>"}}},
                                         GrowthCase{
                                             "ElementTogetherWithOtherNodes",
                                             Limit::Nodes,
                                             "<g/>",
                                             {{"<g/>", "<g/><!--a-->t<?p d?><!--b-->t<rect/>"}}}),
                         CaseName<testing::TestParamInfo<GrowthCase>>);

/// The parser counts the nodes in front of the root element and behind it, too.
INSTANTIATE_TEST_SUITE_P(
    OutsideOfTheRoot, SourceEditLimitTest,
    testing::Values(
        GrowthCase{"CommentInFrontOfTheRoot", Limit::Nodes, "<g/>", {{"<svg ", "<!--a--><svg "}}},
        GrowthCase{
            "InstructionInFrontOfTheRoot", Limit::Nodes, "<g/>", {{"<svg ", "<?p d?><svg "}}},
        GrowthCase{"CommentBehindTheRoot", Limit::Nodes, "<g/>", {{"</svg>", "</svg><!--a-->"}}},
        GrowthCase{"CommentTogetherWithTheClosingTag",
                   Limit::Nodes,
                   "<g/>",
                   {{"</svg>", "</svg ><!--a-->"}}},
        GrowthCase{"CommentsOnBothSides",
                   Limit::Nodes,
                   "<g/>",
                   {{"<svg ", "<!--a--><svg "}, {"</svg>", "</svg><!--b-->"}}}),
    CaseName<testing::TestParamInfo<GrowthCase>>);

struct CommentPlace {
  std::string name;
  std::string front;
  std::string behind;

  friend std::ostream& operator<<(std::ostream& os, const CommentPlace& param) {
    return os << param.name;
  }
};

class CommentOutsideOfTheRootTest : public testing::TestWithParam<CommentPlace> {};

/// The new text has as many nodes as the old one, so it fits.
TEST_P(CommentOutsideOfTheRootTest, LeavesItsPlaceToAnElement) {
  const std::string source = GetParam().front + InSvg("<g/>") + GetParam().behind;
  const std::string changed = InSvg("<g/><rect/>");
  SourceView view = OpenAt(source, Limit::Nodes, SmallestLimit(source, Limit::Nodes));
  EXPECT_THAT(ApplyToPane(view, {source, changed}), IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(changed));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Places, CommentOutsideOfTheRootTest,
                         testing::Values(CommentPlace{"InFront", "<!--a-->", ""},
                                         CommentPlace{"Behind", "", "<!--a-->"}),
                         CaseName<testing::TestParamInfo<CommentPlace>>);

/// An edit of \ref FullDocument that adds nodes.
struct RefusedEditCase {
  std::string name;
  TextEdit edit;

  friend std::ostream& operator<<(std::ostream& os, const RefusedEditCase& param) {
    return os << param.name;
  }
};

/// A document with most of its nodes in a group that no edit touches. The text around an edit is
/// far below the limit, so that only the check of the whole document refuses the edit.
std::string FullDocument() {
  std::string others;
  for (int i = 0; i < 20; ++i) {
    others += "<a/>";
  }
  return InSvg("<g id=\"other\">" + others + "</g><g id=\"edited\"></g>");
}

class RefusedEditTest : public testing::TestWithParam<RefusedEditCase> {};

/// The user can type at the limit for hours, so nothing of a refused edit stays in memory.
TEST_P(RefusedEditTest, LeavesNoNodesBehind) {
  const std::string source = FullDocument();
  SourceView view = OpenAt(source, Limit::Nodes, SmallestLimit(source, Limit::Nodes));
  const auto countNodes = [&view] {
    return view.document().handle()->registry().view<donner::components::TreeComponent>().size();
  };
  const std::size_t before = countNodes();
  const TextEdit& edit = GetParam().edit;
  for (int round = 0; round < 5; ++round) {
    SCOPED_TRACE(testing::Message() << "round " << round);
    EXPECT_THAT(ApplyToPane(view, edit), IsLimitDraft());
    EXPECT_THAT(countNodes(), Eq(before));
    EXPECT_THAT(ApplyToPane(view, {edit.replacement, edit.needle}), IsAccepted());
    EXPECT_THAT(countNodes(), Eq(before));
  }
  EXPECT_THAT(view.paneText(), Eq(source));
}

INSTANTIATE_TEST_SUITE_P(
    Edits, RefusedEditTest,
    testing::Values(
        RefusedEditCase{"NewElement", {"</g></svg>", "<rect><b/>t</rect></g></svg>"}},
        RefusedEditCase{"TagOfTheRootAndNewElement",
                        {"\"><g id=\"other\"", "\" class=\"c\"><path/><g id=\"other\""}},
        RefusedEditCase{"CommentInFrontOfTheRoot", {"<svg ", "<!--a--><svg "}},
        RefusedEditCase{"CommentBehindTheRoot", {"</svg>", "</svg><!--a-->"}},
        RefusedEditCase{"DeclarationAndNewElement",
                        {FullDocument(), "<!DOCTYPE svg [<!ENTITY e \"v\">]>" +
                                             ApplyToText(FullDocument(), {"<a/>", "<a/><b/>"})}}),
    CaseName<testing::TestParamInfo<RefusedEditCase>>);

class ReplacementAtTheLimitTest : public testing::TestWithParam<GrowthCase> {};

/// The result of each edit is as large as the source, so it fits, however often it is repeated.
TEST_P(ReplacementAtTheLimitTest, FitsInEveryRound) {
  const std::string source = InSvg(GetParam().content + "<circle id=\"other\"/>");
  const std::size_t limit = SmallestLimit(source, GetParam().limit);
  for (const bool held : {false, true}) {
    SCOPED_TRACE(held ? "with a handle to a replaced element" : "without a handle");
    SourceView view = OpenAt(source, GetParam().limit, limit);
    const SVGElement other = view.document().querySelector("#other").value();
    const std::optional<SVGElement> replaced =
        held ? view.document().querySelector("#old") : std::nullopt;
    for (int round = 0; round < 3; ++round) {
      for (const TextEdit& edit : GetParam().edits) {
        SCOPED_TRACE(testing::Message() << "round " << round << ": " << edit.replacement);
        EXPECT_THAT(ApplyToPane(view, edit), IsAccepted());
      }
    }
    EXPECT_THAT(view.sourceText(), Eq(source));
    EXPECT_THAT(view.document().querySelector("#other"), Optional(IsElement(other)));
  }
}

INSTANTIATE_TEST_SUITE_P(
    Edits, ReplacementAtTheLimitTest,
    testing::Values(
        GrowthCase{"NodesOfASubtree",
                   Limit::Nodes,
                   "<g><rect id=\"old\"/><rect/></g>",
                   {{"<rect id=\"old\"/><rect/>", "<path/><path/>"},
                    {"<path/><path/>", "<rect id=\"old\"/><rect/>"}}},
        GrowthCase{"NodesOfARenamedElement",
                   Limit::Nodes,
                   "<rect id=\"old\"/>",
                   {{"<rect", "<path"}, {"<path", "<rect"}}},
        GrowthCase{"NodesOfARenamedParent",
                   Limit::Nodes,
                   "<g id=\"old\"><!--c--><a b=\"1\"/></g>",
                   {{"<g id=\"old\"><!--c--><a b=\"1\"/></g>",
                     "<defs id=\"old\"><!--c--><a b=\"1\"/></defs>"},
                    {"<defs id=\"old\"><!--c--><a b=\"1\"/></defs>",
                     "<g id=\"old\"><!--c--><a b=\"1\"/></g>"}}},
        GrowthCase{"NodesInAnotherOrder",
                   Limit::Nodes,
                   "<rect id=\"old\"/><path id=\"b\"/>",
                   {{"<rect id=\"old\"/><path id=\"b\"/>", "<path id=\"b\"/><rect id=\"old\"/>"},
                    {"<path id=\"b\"/><rect id=\"old\"/>", "<rect id=\"old\"/><path id=\"b\"/>"}}},
        GrowthCase{"AttributesOfAnElement",
                   Limit::AttributesOfAnElement,
                   "<rect id=\"old\" x=\"1\"/>",
                   {{"x=\"1\"", "y=\"1\""}, {"y=\"1\"", "x=\"1\""}}},
        GrowthCase{"AttributesOfASubtree",
                   Limit::AllAttributes,
                   "<g><rect id=\"old\" x=\"1\"/></g>",
                   {{"<rect id=\"old\" x=\"1\"/>", "<path y=\"1\"/><path y=\"2\"/>"},
                    {"<path y=\"1\"/><path y=\"2\"/>", "<rect id=\"old\" x=\"1\"/>"}}},
        GrowthCase{"DepthOfASubtree",
                   Limit::Depth,
                   "<g><g id=\"old\"><a/></g></g>",
                   {{"<g id=\"old\"><a/></g>", "<a><path/></a>"},
                    {"<a><path/></a>", "<g id=\"old\"><a/></g>"}}}),
    CaseName<testing::TestParamInfo<GrowthCase>>);

/// The budget for parsed values that a case is about.
enum class Budget {
  Document,
  Family,  ///< Shared with the documents that this one uses.
};

struct BudgetCase {
  std::string name;
  Budget budget = Budget::Document;
  std::string content;
  /// Changes a short value to a long one of the same kind.
  TextEdit edit;
  /// Changes the long value to another one that is as long.
  TextEdit same;

  friend std::ostream& operator<<(std::ostream& os, const BudgetCase& param) {
    return os << param.name;
  }
};

/// Opens \p text with \p bytes for parsed values.
ParseResult<SourceView> OpenWithBudget(std::string_view text, Budget budget, std::size_t bytes,
                                       ParseWarningSink& warnings) {
  SourceView::Options options;
  SVGDocument::Settings settings;
  if (budget == Budget::Document) {
    options.parseOptions.maximumParsedPayloadSize = bytes;
  } else {
    components::DocumentResourceFamilyBudget::Limits limits;
    limits.parsedPayloadBytes = bytes;
    limits.maximumTotalRetainedBytes = bytes;
    settings.resourceFamilyBudget =
        std::make_shared<components::DocumentResourceFamilyBudget>(limits);
  }
  return SourceView::Open(text, warnings, options, std::move(settings));
}

/// Whether \p text opens without a warning with \p bytes for parsed values.
bool FitsInBudget(std::string_view text, Budget budget, std::size_t bytes) {
  ParseWarningSink warnings;
  const bool opens = !OpenWithBudget(text, budget, bytes, warnings).hasError();
  return opens && !warnings.hasWarnings();
}

/// The smallest budget with which \p text opens without a warning.
std::size_t SmallestBudget(std::string_view text, Budget budget) {
  std::size_t tooSmall = 0;
  std::size_t enough = 1;
  while (!FitsInBudget(text, budget, enough)) {
    tooSmall = enough;
    enough *= 2;
    if (enough > (std::size_t{1} << 28)) {
      ADD_FAILURE() << "The text does not open without a warning: " << text;
      return enough;
    }
  }
  while (enough - tooSmall > 1) {
    const std::size_t middle = tooSmall + (enough - tooSmall) / 2;
    (FitsInBudget(text, budget, middle) ? enough : tooSmall) = middle;
  }
  return enough;
}

class ValueBudgetTest : public testing::TestWithParam<BudgetCase> {
protected:
  std::string source() const { return InSvg(GetParam().content); }
  std::string result() const { return ApplyToText(source(), GetParam().edit); }

  SourceView open(std::string_view text, std::size_t bytes) const {
    ParseWarningSink warnings = ParseWarningSink::Disabled();
    ParseResult<SourceView> opened = OpenWithBudget(text, GetParam().budget, bytes, warnings);
    EXPECT_FALSE(opened.hasError());
    return std::move(opened).result();
  }
};

TEST_P(ValueBudgetTest, DependsOnTheValue) {
  EXPECT_THAT(SmallestBudget(result(), GetParam().budget),
              Gt(SmallestBudget(source(), GetParam().budget)));
}

/// The replaced value does not count, however often it is replaced.
TEST_P(ValueBudgetTest, FitsAtTheLimitInEveryRound) {
  SourceView view = open(source(), SmallestBudget(result(), GetParam().budget));
  const TextEdit& same = GetParam().same;
  EXPECT_THAT(ApplyToPane(view, GetParam().edit), AllOf(IsAccepted(), HasNoDiagnostic()));
  for (int round = 0; round < 3; ++round) {
    EXPECT_THAT(ApplyToPane(view, same), AllOf(IsAccepted(), HasNoDiagnostic()));
    EXPECT_THAT(ApplyToPane(view, {same.replacement, same.needle}),
                AllOf(IsAccepted(), HasNoDiagnostic()));
  }
  EXPECT_THAT(view.sourceText(), Eq(result()));
}

/// The text keeps a value that does not fit, the document is the same as after opening that text,
/// and the user is told.
TEST_P(ValueBudgetTest, KeepsAValueOverTheLimitInTheText) {
  const TextEdit& edit = GetParam().edit;
  const std::size_t budget = SmallestBudget(result(), GetParam().budget) - 1;
  SourceView view = open(source(), budget);
  const std::size_t bytes = BytesOfParsedValues(view.document());

  EXPECT_THAT(ApplyToPane(view, edit), AllOf(IsAccepted(), Not(HasNoDiagnostic())));
  EXPECT_THAT(view.sourceText(), Eq(result()));
  SourceView parsed = open(result(), budget);
  EXPECT_THAT(tests::CompareDocumentsParity(view.document(), parsed.document(), 0).mismatches,
              IsEmpty());
  EXPECT_THAT(BytesOfParsedValues(view.document()), Eq(BytesOfParsedValues(parsed.document())));

  EXPECT_THAT(ApplyToPane(view, {edit.replacement, edit.needle}),
              AllOf(IsAccepted(), HasNoDiagnostic()));
  EXPECT_THAT(BytesOfParsedValues(view.document()), Eq(bytes));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// An element that did not fit when the text was opened gets all its values once it is shorter.
TEST_P(ValueBudgetTest, SetsAllValuesOnceTheTextFits) {
  const TextEdit& edit = GetParam().edit;
  SourceView view = open(result(), SmallestBudget(result(), GetParam().budget) - 1);
  EXPECT_THAT(ApplyToPane(view, {edit.replacement, edit.needle}),
              AllOf(IsAccepted(), HasNoDiagnostic()));
  EXPECT_THAT(view.sourceText(), Eq(source()));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Values, ValueBudgetTest,
    testing::Values(BudgetCase{"Attribute",
                               Budget::Document,
                               "<rect x=\"0\" y=\"3\" fill=\"red\"/>",
                               {"x=\"0\"", "x=\"" + std::string(2000, '1') + "\""},
                               {std::string(2000, '1'), std::string(2000, '2')}},
                    BudgetCase{"Text",
                               Budget::Document,
                               "<text>a</text>",
                               {">a<", ">" + std::string(5000, 'b') + "<"},
                               {std::string(5000, 'b'), std::string(5000, 'c')}},
                    BudgetCase{"Stylesheet",
                               Budget::Document,
                               "<style>a{x:0}</style>",
                               {"x:0", "x:" + std::string(5000, '1')},
                               {std::string(5000, '1'), std::string(5000, '2')}},
                    BudgetCase{"StylesheetOfAFamily",
                               Budget::Family,
                               "<style>a{x:0}</style>",
                               {"x:0", "x:" + std::string(5000, '1')},
                               {std::string(5000, '1'), std::string(5000, '2')}}),
    CaseName<testing::TestParamInfo<BudgetCase>>);

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

/// The contents that the `<text>`, `<style>` and `<title>` elements of \p document use, which can
/// be missing although the document has the text nodes.
std::vector<RcString> ContentsInUse(SVGDocument& document) {
  std::vector<RcString> contents;
  for (const SVGElement& element : document.querySelectorAll("text, style, title")) {
    const EntityHandle handle = element.entityHandle();
    if (const auto* text = handle.try_get<components::TextComponent>()) {
      contents.push_back(text->text);
    } else if (const auto* style = handle.try_get<components::StylesheetComponent>()) {
      contents.push_back(style->text);
    } else if (const auto* title = handle.try_get<components::DescriptiveTextComponent>()) {
      contents.push_back(title->text);
    } else {
      contents.emplace_back();
    }
  }
  return contents;
}

/// Expect that \p view has the same document as \p parsed.
void ExpectSameDocument(SourceView& view, SourceView parsed) {
  EXPECT_THAT(tests::CompareDocumentsParity(view.document(), parsed.document(), 0).mismatches,
              IsEmpty());
  EXPECT_THAT(ContentsInUse(view.document()), Eq(ContentsInUse(parsed.document())));
  EXPECT_THAT(BytesOfParsedValues(view.document()), Eq(BytesOfParsedValues(parsed.document())));
}

/// A document with two elements that share the budget for parsed values.
class SharedValueBudgetTest : public testing::Test {
protected:
  static std::string text(const std::string& x) {
    return InSvg("<rect x=\"" + x + "\"/><circle fill=\"red\" r=\"" + kLong + "\"/>");
  }

  /// Open \p text with a budget that is one byte too small for two long values.
  static SourceView open(const std::string& text) {
    const std::size_t bytes =
        SmallestBudget(SharedValueBudgetTest::text(kLong), Budget::Document) - 1;
    ParseWarningSink warnings = ParseWarningSink::Disabled();
    ParseResult<SourceView> opened = OpenWithBudget(text, Budget::Document, bytes, warnings);
    EXPECT_FALSE(opened.hasError());
    return std::move(opened).result();
  }

  /// Expect the same document as one that opens with the text of \p view and the same budget.
  static void expectSameAsOpened(SourceView& view) {
    ExpectSameDocument(view, open(std::string(view.sourceText())));
  }

  static inline const std::string kLong = std::string(2000, '1');
};

/// A shorter value makes room for a later element that did not fit.
TEST_F(SharedValueBudgetTest, SetsTheValuesOfALaterElementOnceThereIsRoom) {
  SourceView view = open(text(kLong));
  EXPECT_THAT(ApplyToPane(view, {"x=\"" + kLong, "x=\"0"}), IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(text("0")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// A declaration has its meaning for the elements below, also if the attributes do not fit.
TEST_F(SharedValueBudgetTest, UsesTheDeclarationOfAnElementWithoutRoom) {
  const auto source = [](const std::string& declaration) {
    return InSvg("<rect x=\"" + kLong + "\"/><g" + declaration + " fill=\"red\" r=\"" + kLong +
                 "\"><circle r=\"1\"/></g>");
  };
  const std::string declaration = " xmlns=\"http://example.test/other\"";
  SourceView view = open(source(""));
  EXPECT_THAT(ApplyToPane(view, {"<g", "<g" + declaration}), IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(source(declaration)));
  expectSameAsOpened(view);

  EXPECT_THAT(ApplyToPane(view, {declaration, ""}), IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(source("")));
  expectSameAsOpened(view);

  EXPECT_THAT(ApplyToPane(view, {"<g", "<g" + declaration}), IsAccepted());
  EXPECT_THAT(ApplyToPane(view, {"x=\"" + kLong, "x=\"0"}), IsAccepted());
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// An element with contents that shares the budget for parsed values with one before it.
class SharedValueBudgetWithContentsTest : public SharedValueBudgetTest,
                                          public testing::WithParamInterface<std::string> {
protected:
  /// Like \ref SharedValueBudgetTest::text, with the tag and the contents of the parameter.
  static std::string text(const std::string& x) {
    const std::string& tag = GetParam();
    const std::string contents = tag == "style" ? "rect{fill:red}" : "<tspan>a</tspan>b<title/>";
    return InSvg("<rect x=\"" + x + "\"/><" + tag + " fill=\"red\" r=\"" + kLong + "\">" +
                 contents + "</" + tag + ">");
  }
};

TEST_P(SharedValueBudgetWithContentsTest, SetsTheValuesOfAnOpenedElementOnceThereIsRoom) {
  SourceView view = open(text(kLong));
  EXPECT_THAT(ApplyToPane(view, {"x=\"" + kLong, "x=\"0"}), IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(text("0")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
  expectSameAsOpened(view);
}

/// As in a document that is opened, an element without room has no contents either.
TEST_P(SharedValueBudgetWithContentsTest, RemovesTheContentsOfAnElementWithoutRoom) {
  SourceView view = open(text("0"));
  EXPECT_THAT(ApplyToPane(view, {"x=\"0", "x=\"" + kLong}), IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(text(kLong)));
  expectSameAsOpened(view);

  EXPECT_THAT(Find(view.document(), "rect").setAttribute("x", "0"), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(text("0")));
  expectSameAsOpened(view);
}

TEST_P(SharedValueBudgetWithContentsTest, SetsTheValuesOfATypedElementOnceThereIsRoom) {
  const std::string before = "<rect x=\"" + kLong + "\"/>";
  const std::string after = text(kLong);
  SourceView view = open(InSvg(before));
  const std::size_t start = after.find(before) + before.size();
  const std::string added = after.substr(start, after.rfind("</svg>") - start);
  EXPECT_THAT(ApplyToPane(view, {before, before + added}),
              AllOf(IsAccepted(), Not(HasNoDiagnostic())));
  EXPECT_THAT(view.sourceText(), Eq(after));
  expectSameAsOpened(view);

  EXPECT_THAT(ApplyToPane(view, {"x=\"" + kLong, "x=\"0"}), IsAccepted());
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
  expectSameAsOpened(view);
}

INSTANTIATE_TEST_SUITE_P(Elements, SharedValueBudgetWithContentsTest,
                         testing::Values("g", "text", "style"),
                         [](const auto& info) { return info.param; });

/// The first elements get the budget when a text is opened, so a value that grows takes it from the
/// elements behind it.
TEST_F(SharedValueBudgetTest, RemovesTheValuesOfALaterElementWithoutRoom) {
  SourceView view = open(text("0"));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
  EXPECT_THAT(ApplyToPane(view, {"x=\"0", "x=\"" + kLong}),
              AllOf(IsAccepted(), Not(HasNoDiagnostic())));
  EXPECT_THAT(view.sourceText(), Eq(text(kLong)));
  expectSameAsOpened(view);
}

/// An element that loses its room has no reference, also if the prefix of its `href` got another
/// meaning in the same edit.
TEST_F(SharedValueBudgetTest, RemovesTheReferenceOfAMovedElementWithoutRoom) {
  const std::string front = "<rect x=\"" + kLong + "\"/>";
  const std::string before =
      "<g xmlns:x=\"http://www.w3.org/1999/xlink\"><a id=\"e\" x:href=\"#t\" r=\"1\"/></g>";
  const std::string after =
      "<switch xmlns:x=\"urn:other\"><a id=\"e\" x:href=\"#t\" r=\"" + kLong + "\"/></switch>";
  const std::size_t budget = SmallestBudget(InSvg(front + after), Budget::Document) - 1;
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  SourceView view =
      OpenWithBudget(InSvg(front + before), Budget::Document, budget, warnings).result();
  const SVGElement element = Find(view.document(), "#e");
  EXPECT_THAT(element.cast<SVGAElement>().href(), Eq(RcString("#t")));

  EXPECT_THAT(ApplyToPane(view, {before, after}), AllOf(IsAccepted(), Not(HasNoDiagnostic())));

  // Without room for its attributes, the element has no id either.
  EXPECT_THAT(Find(view.document(), "a"), IsElement(element));
  EXPECT_THAT(element.cast<SVGAElement>().href(), Eq(std::nullopt));
  ExpectSameDocument(
      view, OpenWithBudget(InSvg(front + after), Budget::Document, budget, warnings).result());
}

/// A text that gets shorter makes room for a style sheet that the same edit adds.
struct NewSheetCase {
  std::string name;
  std::string tagInFront;
  std::string tagBehind;

  friend std::ostream& operator<<(std::ostream& os, const NewSheetCase& param) {
    return os << param.name;
  }
};

class NewSheetNextToAShorterTextTest : public testing::TestWithParam<NewSheetCase> {};

TEST_P(NewSheetNextToAShorterTextTest, HasRoomWithoutAnError) {
  const std::string longText = "<text>" + std::string(20000, 'b') + "</text>";
  const std::string result = GetParam().tagInFront + "<text>s</text>" + GetParam().tagBehind;
  const std::size_t budget = SmallestBudget(InSvg(longText), Budget::Document);
  ASSERT_THAT(SmallestBudget(InSvg(result), Budget::Document), testing::Lt(budget));
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  SourceView view = OpenWithBudget(InSvg(longText), Budget::Document, budget, warnings).result();
  const SVGElement text = Find(view.document(), "text");

  EXPECT_THAT(ApplyToPane(view, {longText, result}), AllOf(IsAccepted(), HasNoDiagnostic()));

  EXPECT_THAT(view.sourceText(), Eq(InSvg(result)));
  EXPECT_THAT(Find(view.document(), "text"), IsElement(text));
  ExpectSameDocument(view,
                     OpenWithBudget(InSvg(result), Budget::Document, budget, warnings).result());
}

INSTANTIATE_TEST_SUITE_P(Places, NewSheetNextToAShorterTextTest,
                         testing::Values(NewSheetCase{"Behind", "", "<style>a{x:1}</style>"},
                                         NewSheetCase{"InFront", "<style>a{x:1}</style>", ""}),
                         CaseName<testing::TestParamInfo<NewSheetCase>>);

/// An element whose contents share the budget for parsed values with the attributes of others.
struct ContentsCase {
  std::string name;
  std::string content;

  friend std::ostream& operator<<(std::ostream& os, const ContentsCase& param) {
    return os << param.name;
  }
};

class SharedBudgetForContentsTest : public testing::TestWithParam<ContentsCase> {
protected:
  /// Open \p text with a budget that is one byte too small for the contents and the attribute
  /// `x="1"` of a `<rect>`.
  static SourceView open(std::string_view text) {
    const std::string all = InSvg("<rect x=\"1\"/>" + GetParam().content);
    ParseWarningSink warnings = ParseWarningSink::Disabled();
    ParseResult<SourceView> opened =
        OpenWithBudget(text, Budget::Document, SmallestBudget(all, Budget::Document) - 1, warnings);
    EXPECT_FALSE(opened.hasError());
    return std::move(opened).result();
  }
};

TEST_P(SharedBudgetForContentsTest, SetsTheContentsOnceThereIsRoom) {
  SourceView view = open(InSvg("<rect x=\"1\"/>" + GetParam().content));
  EXPECT_THAT(ContentsInUse(view.document()), testing::ElementsAre(Eq("")));

  EXPECT_THAT(ApplyToPane(view, {" x=\"1\"", ""}), IsAccepted());
  EXPECT_THAT(ContentsInUse(view.document()), testing::ElementsAre(Not(Eq(""))));
  ExpectSameDocument(view, open(view.sourceText()));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

const ContentsCase kTextContents{"Text", "<text>word</text>"};
const ContentsCase kTitleContents{"Title", "<title>word</title>"};

INSTANTIATE_TEST_SUITE_P(Contents, SharedBudgetForContentsTest,
                         testing::Values(kTextContents, kTitleContents,
                                         ContentsCase{"Style", "<style>a{x:1}</style>"}),
                         CaseName<testing::TestParamInfo<ContentsCase>>);

/// Contents that need as much room while they are read as afterwards.
class SharedBudgetForTextTest : public SharedBudgetForContentsTest {};

/// The first elements get the budget when a text is opened, so an attribute takes it from the
/// contents behind it.
TEST_P(SharedBudgetForTextTest, RemovesTheContentsBehindANewAttribute) {
  SourceView view = open(InSvg("<rect/>" + GetParam().content));
  EXPECT_THAT(ContentsInUse(view.document()), testing::ElementsAre(Not(Eq(""))));

  EXPECT_THAT(ApplyToPane(view, {"<rect", "<rect x=\"1\""}), IsAccepted());
  EXPECT_THAT(ContentsInUse(view.document()), testing::ElementsAre(Eq("")));
  ExpectSameDocument(view, open(view.sourceText()));

  EXPECT_THAT(ApplyToPane(view, {" x=\"1\"", ""}), IsAccepted());
  ExpectSameDocument(view, open(view.sourceText()));
}

TEST_P(SharedBudgetForTextTest, KeepsTheContentsInFrontOfANewAttribute) {
  SourceView view = open(InSvg(GetParam().content + "<rect/>"));
  EXPECT_THAT(ApplyToPane(view, {"<rect", "<rect x=\"1\""}),
              AllOf(IsAccepted(), Not(HasNoDiagnostic())));
  EXPECT_THAT(ContentsInUse(view.document()), testing::ElementsAre(Not(Eq(""))));
  ExpectSameDocument(view, open(view.sourceText()));
}

INSTANTIATE_TEST_SUITE_P(Contents, SharedBudgetForTextTest,
                         testing::Values(kTextContents, kTitleContents),
                         CaseName<testing::TestParamInfo<ContentsCase>>);

/// A long value that is set on the canvas.
struct LongValueCase {
  std::string name;
  std::string content;  ///< Has an element with the ID `e`.
  Expected<void, DomError> (*change)(SVGElement element);

  friend std::ostream& operator<<(std::ostream& os, const LongValueCase& param) {
    return os << param.name;
  }
};

class CanvasValueBudgetTest : public testing::TestWithParam<LongValueCase> {
protected:
  /// Open the content with \p bytes more for parsed values than it needs.
  static SourceView openWithRoomFor(std::size_t bytes) {
    const std::string source = InSvg(GetParam().content);
    ParseWarningSink warnings = ParseWarningSink::Disabled();
    ParseResult<SourceView> opened = OpenWithBudget(
        source, Budget::Document, SmallestBudget(source, Budget::Document) + bytes, warnings);
    EXPECT_FALSE(opened.hasError());
    return std::move(opened).result();
  }
};

TEST_P(CanvasValueBudgetTest, IsSetIfThereIsRoom) {
  SourceView view = openWithRoomFor(std::size_t{1} << 24);
  EXPECT_THAT(GetParam().change(Find(view.document(), "#e")), Succeeds());
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// Unlike text that is typed in the source, a value from the canvas is refused.
TEST_P(CanvasValueBudgetTest, IsRefusedWithoutRoom) {
  SourceView view = openWithRoomFor(100);
  const ViewState before = StateOf(view);
  const std::size_t bytes = BytesOfParsedValues(view.document());

  EXPECT_THAT(GetParam().change(Find(view.document(), "#e")), Not(Succeeds()));

  EXPECT_THAT(StateOf(view), Eq(before));
  EXPECT_THAT(BytesOfParsedValues(view.document()), Eq(bytes));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Values, CanvasValueBudgetTest,
    testing::Values(LongValueCase{"Attribute", "<rect id=\"e\" x=\"0\"/>",
                                  [](SVGElement element) {
                                    return element.setAttribute("x", std::string(5000, '1'));
                                  }},
                    LongValueCase{"Text", "<text id=\"e\">a</text>",
                                  [](SVGElement element) {
                                    return element.setTextContent(std::string(5000, 'b'));
                                  }},
                    LongValueCase{"Stylesheet", "<style id=\"e\">a{x:0}</style>",
                                  [](SVGElement element) {
                                    return element.setTextContent("a{x:" + std::string(5000, '1') +
                                                                  "}");
                                  }}),
    CaseName<testing::TestParamInfo<LongValueCase>>);

/// The attributes of a new element count when it is inserted. Then it is the same as in a document
/// that opens with it: the text has the value, and the element does not use it.
TEST(CanvasValueBudget, CountsTheAttributesOfANewElementWhenItIsInserted) {
  const std::string source = InSvg("<g id=\"to\"/>");
  // Room for one short attribute. An attribute costs 128 bytes, and each byte of it 64.
  const std::size_t budget = SmallestBudget(source, Budget::Document) + 300;
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  SourceView view = OpenWithBudget(source, Budget::Document, budget, warnings).result();
  SVGElement element = SVGElement::CreateElement(view.document(), "rect").value();
  const std::string longValue(5000, '1');

  EXPECT_THAT(element.setAttribute("x", longValue), Succeeds());
  EXPECT_THAT(element.getAttribute("x"), Optional(Eq(longValue)));
  EXPECT_THAT(view.sourceText(), Eq(source));

  EXPECT_THAT(Find(view.document(), "#to").appendChild(element), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<g id=\"to\"><rect x=\"" + longValue + "\"/></g>")));
  SourceView parsed =
      OpenWithBudget(view.sourceText(), Budget::Document, budget, warnings).result();
  EXPECT_THAT(tests::CompareDocumentsParity(view.document(), parsed.document(), 0).mismatches,
              IsEmpty());
  EXPECT_THAT(BytesOfParsedValues(view.document()), Eq(BytesOfParsedValues(parsed.document())));

  EXPECT_THAT(element.setAttribute("x", "1"), Succeeds());
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// Text of another type that does not fit leaves no old text for a style sheet that becomes CSS.
TEST(CanvasValueBudget, NewCssTypeUsesTheTextOfTheSource) {
  const std::string source =
      InSvg("<style type=\"text/plain\">rect{opacity:.2}</style><rect id=\"r\"/>");
  // Room for the short style sheet, which needs 512 bytes for each of its bytes while it is read,
  // but not for the long text. The type gives a warning, so \ref SmallestBudget does not work here.
  SourceView unlimited = OpenView(source);
  const std::size_t budget = BytesOfParsedValues(unlimited.document()) + 16 * 1024;
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  SourceView view = OpenWithBudget(source, Budget::Document, budget, warnings).result();
  EXPECT_THAT(ApplyToPane(view, {".2", ".3"}), AllOf(IsAccepted(), HasNoDiagnostic()));
  EXPECT_THAT(ApplyToPane(view, {".3}", ".4}/*" + std::string(20 * 1024, 'a') + "*/"}),
              AllOf(IsAccepted(), Not(HasNoDiagnostic())));

  EXPECT_THAT(Find(view.document(), "style").setAttribute("type", "text/css"), Succeeds());
  EXPECT_THAT(Find(view.document(), "rect").getComputedStyle().opacity.get(), Optional(1.0));
  ExpectSameDocument(
      view, OpenWithBudget(view.sourceText(), Budget::Document, budget, warnings).result());
}

/// An edit that gives a `<style>` text of another type than CSS.
struct OtherStyleTypeCase {
  std::string name;
  std::string content;
  TextEdit edit;

  friend std::ostream& operator<<(std::ostream& os, const OtherStyleTypeCase& param) {
    return os << param.name;
  }
};

class OtherStyleTypeBudgetTest : public testing::TestWithParam<OtherStyleTypeCase> {};

/// Opening a text reserves nothing for such a style, so its text takes no room from an element that
/// is added after the edit.
TEST_P(OtherStyleTypeBudgetTest, LeavesTheRoomToANewElement) {
  const TextEdit insertion{"<rect width=\"1\"/>",
                           "<rect width=\"1\"/><circle r=\"" + std::string(99, '0') + "1\"/>"};
  const std::string source = InSvg(GetParam().content + "<rect width=\"1\"/>");
  const std::string result = ApplyToText(ApplyToText(source, GetParam().edit), insertion);
  SourceView unlimited = OpenView(result);
  const std::size_t budget = BytesOfParsedValues(unlimited.document());
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  SourceView view = OpenWithBudget(source, Budget::Document, budget, warnings).result();

  EXPECT_THAT(ApplyToPane(view, GetParam().edit), IsAccepted());
  EXPECT_THAT(ApplyToPane(view, insertion), IsAccepted());

  EXPECT_THAT(view.sourceText(), Eq(result));
  EXPECT_THAT(Find(view.document(), "circle").cast<SVGCircleElement>().r(), Eq(Lengthd(1)));
  ExpectSameDocument(view, OpenWithBudget(result, Budget::Document, budget, warnings).result());
}

INSTANTIATE_TEST_SUITE_P(Edits, OtherStyleTypeBudgetTest,
                         testing::Values(OtherStyleTypeCase{"ChangedText",
                                                            "<style type=\"text/plain\">" +
                                                                std::string(299, 'a') + "b</style>",
                                                            {"b</style>", "c</style>"}},
                                         OtherStyleTypeCase{
                                             "ChangedType",
                                             "<style>a{x:1}</style>",
                                             {"<style>", "<style type=\"text/plain\">"}}),
                         CaseName<testing::TestParamInfo<OtherStyleTypeCase>>);

/// The same if the style itself had no room for its attributes.
TEST(PaneValueBudget, ReservesNothingForTheTextOfAnotherStyleTypeThatGetsRoom) {
  const std::string longValue(100, '1');
  const std::string source =
      InSvg("<rect x=\"" + longValue + "\"/><style type=\"text/plain\">word</style>");
  SourceView unlimited = OpenView(source);
  const std::size_t budget = BytesOfParsedValues(unlimited.document()) - 1;
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  SourceView view = OpenWithBudget(source, Budget::Document, budget, warnings).result();

  EXPECT_THAT(ApplyToPane(view, {longValue, "1"}), IsAccepted());
  ExpectSameDocument(
      view, OpenWithBudget(view.sourceText(), Budget::Document, budget, warnings).result());
}

/// An element that did not fit is removed, and inserted again after there is room.
TEST_F(SharedValueBudgetTest, SetsTheValuesOfAnElementThatIsInsertedAgain) {
  SourceView view = open(text(kLong));
  SVGDocument& document = view.document();
  SVGElement circle = Find(document, "circle");
  circle.remove();
  EXPECT_THAT(Find(document, "rect").setAttribute("x", "0"), Succeeds());
  EXPECT_THAT(document.svgElement().appendChild(circle), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(text("0")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// While an element does not fit, each edit looks once for room for it.
TEST_F(SharedValueBudgetTest, DividesTheBudgetOncePerEdit) {
  SourceView view = open(text(kLong));
  const auto rejections = [&view]() {
    return view.document()
        .registry()
        .ctx()
        .get<components::ParsedPayloadResourceBudget>()
        .securityStats()
        .rejectedReservations;
  };
  const std::size_t before = rejections();
  EXPECT_THAT(ApplyToPane(view, {"<rect ", "<rect a=\"1\" b=\"2\" c=\"3\" "}), IsAccepted());
  EXPECT_THAT(rejections(), Eq(before + 1));
}

/// The budget counts a removed element until nothing refers to it.
TEST(CanvasValueBudget, CountsARemovedElementWhileItCanBeUsed) {
  SourceView view = OpenView(InSvg("<text id=\"e\">" + std::string(5000, 'b') + "</text>"));
  const std::size_t bytes = BytesOfParsedValues(view.document());
  {
    SVGElement element = Find(view.document(), "#e");
    element.remove();
    EXPECT_THAT(BytesOfParsedValues(view.document()), Eq(bytes));
  }
  EXPECT_THAT(BytesOfParsedValues(view.document()), testing::Lt(bytes - 5000));
}

struct CanvasCase {
  std::string name;
  Limit limit = Limit::Nodes;
  std::string content;
  Expected<void, DomError> (*edit)(SVGDocument& document);

  friend std::ostream& operator<<(std::ostream& os, const CanvasCase& param) {
    return os << param.name;
  }
};

/// A new `<g>` with \p depth elements in each other below it.
SVGElement NewNestedGroup(SVGDocument& document, int depth) {
  SVGElement group = SVGElement::CreateElement(document, "g").value();
  SVGElement parent = group;
  for (int i = 0; i < depth; ++i) {
    const SVGElement child = SVGElement::CreateElement(document, "g").value();
    EXPECT_THAT(parent.appendChild(child), Succeeds());
    parent = child;
  }
  return group;
}

class CanvasEditLimitTest : public testing::TestWithParam<CanvasCase> {
protected:
  /// The source after the edit without a small limit.
  std::string result() const {
    SourceView view = OpenView(InSvg(GetParam().content));
    EXPECT_THAT(GetParam().edit(view.document()), Succeeds());
    return std::string(view.sourceText());
  }
};

TEST_P(CanvasEditLimitTest, AppliesAnEditAtTheLimit) {
  const std::string expected = result();
  SourceView view = OpenAt(InSvg(GetParam().content), GetParam().limit,
                           SmallestLimit(expected, GetParam().limit));
  EXPECT_THAT(GetParam().edit(view.document()), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(expected));
}

TEST_P(CanvasEditLimitTest, RefusesAnEditOverTheLimit) {
  SourceView view = OpenAt(InSvg(GetParam().content), GetParam().limit,
                           SmallestLimit(result(), GetParam().limit) - 1);
  const std::string source(view.sourceText());
  const std::vector<std::string> ranges = DescribeRanges(view);
  EXPECT_THAT(GetParam().edit(view.document()), Not(Succeeds()));
  EXPECT_THAT(view.sourceText(), Eq(source));
  EXPECT_THAT(DescribeRanges(view), Eq(ranges));
}

INSTANTIATE_TEST_SUITE_P(
    Edits, CanvasEditLimitTest,
    testing::Values(
        CanvasCase{"NodesInsert", Limit::Nodes, "<g id=\"g\"/>",
                   [](SVGDocument& document) {
                     return Find(document, "#g").appendChild(NewNestedGroup(document, 0));
                   }},
        CanvasCase{"NodesInsertSubtree", Limit::Nodes, "<g id=\"g\"/>",
                   [](SVGDocument& document) {
                     return Find(document, "#g").appendChild(NewNestedGroup(document, 2));
                   }},
        CanvasCase{"DepthInsertSubtree", Limit::Depth, "<g><g id=\"g\"/></g>",
                   [](SVGDocument& document) {
                     return Find(document, "#g").appendChild(NewNestedGroup(document, 1));
                   }},
        CanvasCase{"DepthMove", Limit::Depth, "<g id=\"g\"><a/></g><g><g id=\"to\"/></g>",
                   [](SVGDocument& document) {
                     return Find(document, "#to").appendChild(Find(document, "#g"));
                   }}),
    CaseName<testing::TestParamInfo<CanvasCase>>);

/// A move does not add nodes, so it is possible in a document that has as many as are allowed.
TEST(CanvasMoveLimit, IsPossibleAtTheNodeLimit) {
  const std::string source = InSvg("<g id=\"g\"><!--c--><a/></g><defs id=\"to\"/>");
  SourceView view = OpenAt(source, Limit::Nodes, SmallestLimit(source, Limit::Nodes));
  SVGDocument& document = view.document();
  const std::uint64_t revision = document.handle()->revision();
  EXPECT_THAT(Find(document, "#to").appendChild(Find(document, "#g")), Succeeds());
  EXPECT_THAT(DifferencesFromFreshParse(view, revision), IsEmpty());
}

/// The removed text of an element does not count when the element is inserted with a new one.
TEST(CanvasMoveLimit, ChangedTextCanBeInsertedAtTheNodeLimit) {
  const std::string source = InSvg("<g id=\"to\"/><text id=\"e\">a</text>");
  SourceView view = OpenAt(source, Limit::Nodes, SmallestLimit(source, Limit::Nodes));
  SVGElement element = Find(view.document(), "#e");
  element.remove();
  EXPECT_THAT(element.setTextContent("b"), Succeeds());
  EXPECT_THAT(Find(view.document(), "#to").appendChild(element), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<g id=\"to\"><text id=\"e\">b</text></g>")));
}

/// A `style` attribute that updateStyle() adds counts like any other.
class UpdatedStyleLimitTest : public testing::Test {
protected:
  /// Allow \p count attributes in the document, which has the `xmlns` and the `id`.
  void allowAttributes(std::uint64_t count) {
    view_.document()
        .registry()
        .ctx()
        .get<xml::components::XMLDocumentContext>()
        .maximumSourceEditTotalAttributes = count;
  }

  SourceView view_ = OpenView(InSvg("<rect id=\"r\"/>"));
  SVGElement rect_ = Find(view_.document(), "#r");
};

TEST_F(UpdatedStyleLimitTest, CountsTheNewAttribute) {
  allowAttributes(3);
  rect_.updateStyle("fill:red");
  EXPECT_THAT(rect_.getAttribute("style"), Optional(Eq("fill:red")));
  EXPECT_THAT(rect_.setAttribute("x", "1"), IsDomError(DomErrorType::OperationError));

  rect_.updateStyle("fill:blue");
  EXPECT_THAT(rect_.setAttribute("x", "1"), IsDomError(DomErrorType::OperationError));

  rect_.removeAttribute("style");
  EXPECT_THAT(rect_.setAttribute("x", "1"), Succeeds());
  EXPECT_THAT(rect_.setAttribute("y", "1"), IsDomError(DomErrorType::OperationError));
  EXPECT_THAT(DifferencesFromFreshParse(view_, 0), IsEmpty());
}

TEST_F(UpdatedStyleLimitTest, RefusesTheNewAttributeAtTheLimit) {
  allowAttributes(2);
  rect_.updateStyle("fill:red");
  EXPECT_THAT(rect_.getAttribute("style"), Eq(std::nullopt));
  EXPECT_THAT(view_.sourceText(), Eq(InSvg("<rect id=\"r\"/>")));
}

/// Add a new element to the root of \p document.
Expected<void, DomError> AppendElement(SVGDocument& document) {
  return document.svgElement().appendChild(SVGElement::CreateElement(document, "g").value());
}

/// Elements that were added while there was no view count for the next view.
TEST(CanvasLimitOfTheNextView, CountsElementsAddedWithoutAView) {
  SVGDocument document;
  document.xmlDocument().setSourceEditTreeLimits(4, 10);
  {
    const Expected<SourceView, DomError> view = SourceView::Attach(document);
    ASSERT_THAT(view, Succeeds());
    EXPECT_THAT(AppendElement(document), Succeeds());
  }
  EXPECT_THAT(AppendElement(document), Succeeds());
  EXPECT_THAT(AppendElement(document), Succeeds());

  const Expected<SourceView, DomError> next = SourceView::Attach(document);
  ASSERT_THAT(next, Succeeds());
  EXPECT_THAT(AppendElement(document), IsDomError(DomErrorType::OperationError));
}

/// Elements that were removed while there was no view do not count for the next view.
TEST(CanvasLimitOfTheNextView, DoesNotCountElementsRemovedWithoutAView) {
  SVGDocument document;
  document.xmlDocument().setSourceEditTreeLimits(4, 10);
  {
    const Expected<SourceView, DomError> view = SourceView::Attach(document);
    ASSERT_THAT(view, Succeeds());
    for (int i = 0; i < 3; ++i) {
      EXPECT_THAT(AppendElement(document), Succeeds());
    }
  }
  document.svgElement().firstChild()->remove();

  const Expected<SourceView, DomError> next = SourceView::Attach(document);
  ASSERT_THAT(next, Succeeds());
  EXPECT_THAT(AppendElement(document), Succeeds());
}

/// Elements that were added while there was no view can exceed the limit. Then no more can be
/// added, but the others can still be changed and removed.
TEST(CanvasLimitOfTheNextView, AllowsOtherChangesOverTheLimit) {
  SVGDocument document;
  document.xmlDocument().setSourceEditTreeLimits(4, 10);
  for (int i = 0; i < 5; ++i) {
    EXPECT_THAT(AppendElement(document), Succeeds());
  }
  const Expected<SourceView, DomError> view = SourceView::Attach(document);
  ASSERT_THAT(view, Succeeds());

  EXPECT_THAT(AppendElement(document), IsDomError(DomErrorType::OperationError));
  EXPECT_THAT(document.svgElement().setAttribute("class", "a"), Succeeds());
  SVGElement first = document.svgElement().firstChild().value();
  EXPECT_THAT(document.svgElement().removeChild(first), Succeeds());
  EXPECT_THAT(document.svgElement().appendChild(first), IsDomError(DomErrorType::OperationError));
}

/// \p count attributes with different names that start with \p prefix.
std::string ManyAttributes(std::string_view prefix, int count) {
  std::string attributes;
  for (int i = 0; i < count; ++i) {
    attributes += " " + std::string(prefix) + std::to_string(i) + "=\"u\"";
  }
  return attributes;
}

/// The namespaces in scope of an edit can have more declarations than one element can have. They
/// are not attributes of an element in the edit, and those are still limited.
TEST(SourceAttributeLimit, DoesNotCountTheNamespacesInScope) {
  SourceView view = OpenView(InSvg("<g" + ManyAttributes("xmlns:a", 600) + "><g" +
                                   ManyAttributes("xmlns:b", 600) + "><rect/></g></g>"));

  EXPECT_THAT(ApplyToPane(view, {"<rect/>", "<rect a1:x=\"1\" b599:y=\"2\"/><path/>"}),
              IsAccepted());
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());

  EXPECT_THAT(ApplyToPane(view, {"<path/>", "<path" + ManyAttributes("c", 1000) + "/>"}),
              IsAccepted());
  EXPECT_THAT(ApplyToPane(view, {"<path", "<path d=\"M0 0\""}), IsLimitDraft());
}

/// An edit reads the changed text with a placeholder for the elements in it that it keeps. The
/// attribute of a placeholder is none of the document.
TEST(SourceAttributeLimit, DoesNotCountThePlaceholdersOfKeptElements) {
  for (const std::string_view tag : {"<g", "<svg"}) {
    SCOPED_TRACE(tag);
    SourceView view = OpenAt(InSvg("<g><a/></g>"), Limit::AllAttributes, 2);
    EXPECT_THAT(ApplyToPane(view, {std::string(tag), std::string(tag) + " b=\"1\""},
                            /*whileTyping=*/true),
                IsAccepted());
    EXPECT_THAT(ApplyToPane(view, {"<a", "<a c=\"2\""}, /*whileTyping=*/true), IsLimitDraft());
  }
}

/// An edit that fails, and its reason.
struct FailureCase {
  std::string name;
  std::function<void(SourceView::Options&)> setLimit;
  TextEdit edit;
  SourceEditFailureReason reason;

  friend std::ostream& operator<<(std::ostream& os, const FailureCase& param) {
    return os << param.name;
  }
};

/// The second parameter tells whether the user types.
class FailureReasonTest : public testing::TestWithParam<std::tuple<FailureCase, bool>> {};

/// Names in the text that are words of messages about limits do not change the reason.
TEST_P(FailureReasonTest, IsTheErrorAndNotAWordInTheText) {
  const FailureCase& param = std::get<0>(GetParam());
  SourceView::Options options;
  param.setLimit(options);
  SourceView view = OpenView("<!DOCTYPE svg [<!ENTITY e \"v\">]>" + InSvg("<g><b/></g>"), options);

  const SourceEditResult result = ApplyToPane(view, param.edit, std::get<1>(GetParam()));

  EXPECT_THAT(result.accepted, Eq(false));
  EXPECT_THAT(result.keptAsDraft, Eq(true));
  EXPECT_THAT(result.failureReason, Eq(param.reason));
  EXPECT_THAT(result.limitExceeded, Eq(param.reason != SourceEditFailureReason::ParseError));
  EXPECT_THAT(view.hasLimitError(), Eq(result.limitExceeded));
}

INSTANTIATE_TEST_SUITE_P(
    Edits, FailureReasonTest,
    testing::Combine(testing::Values(FailureCase{"NameOfALimitInATag",
                                                 [](SourceView::Options&) {},
                                                 {"<b/>", "<limit exceeded/>"},
                                                 SourceEditFailureReason::ParseError},
                                     FailureCase{"Nodes",
                                                 [](SourceView::Options& options) {
                                                   options.parseOptions.maximumTreeNodes = 4;
                                                 },
                                                 {"<b/>", "<b/><b/>"},
                                                 SourceEditFailureReason::TreeNodeLimit},
                                     FailureCase{"Depth",
                                                 [](SourceView::Options& options) {
                                                   options.parseOptions.maximumTreeDepth = 3;
                                                 },
                                                 {"<b/>", "<b><b><b/></b></b>"},
                                                 SourceEditFailureReason::TreeDepthLimit},
                                     FailureCase{"References",
                                                 [](SourceView::Options& options) {
                                                   options.maxEntitySubstitutions = 1;
                                                 },
                                                 {"<b/>", "<b class=\"&e;&e;\"/>"},
                                                 SourceEditFailureReason::EntitySubstitutionLimit},
                                     FailureCase{"Attributes",
                                                 [](SourceView::Options&) {},
                                                 {"<b/>", "<b" + ManyAttributes("c", 1001) + "/>"},
                                                 SourceEditFailureReason::ParsedPayloadLimit}),
                     testing::Bool()),
    [](const testing::TestParamInfo<FailureReasonTest::ParamType>& info) {
      return std::get<0>(info.param).name + (std::get<1>(info.param) ? "_WhileTyping" : "_AtOnce");
    });

/// The message about a second root element has its name.
TEST(SourceSyntaxDraft, SecondRootWithTheNameOfALimit) {
  for (const std::string_view tag : {"<limit/>", "<entity/>", "<maximum-depth/>"}) {
    SCOPED_TRACE(tag);
    SourceView view = OpenView(InSvg("<g/>"));
    EXPECT_THAT(ApplyToPane(view, {"</svg>", "</svg>" + std::string(tag)}), IsSyntaxDraft());
    EXPECT_THAT(view.hasLimitError(), Eq(false));
  }
}

TEST(SourceAttributeLimit, HoldsForAChangeOnTheCanvas) {
  const std::string source = InSvg("<g id=\"g\" class=\"c\"/>");
  for (const Limit limit : {Limit::AttributesOfAnElement, Limit::AllAttributes}) {
    SCOPED_TRACE(static_cast<int>(limit));
    SourceView view = OpenAt(source, limit, SmallestLimit(source, limit));
    SVGElement element = view.document().querySelector("#g").value();
    EXPECT_THAT(element.setAttribute("x", "1"), Not(Succeeds()));
    EXPECT_THAT(view.sourceText(), Eq(source));
    EXPECT_THAT(element.setAttribute("class", "d"), Succeeds());
  }
}

/// The size of the whole pane counts, drafts included.
TEST(SourceSizeLimit, CountsDrafts) {
  const std::string source = InSvg("<rect id=\"r\" x=\"1\"/>");
  SourceView::Options options;
  options.maximumSourceSize = source.size() + 4;
  SourceView view = OpenView(source, options);
  EXPECT_THAT(ApplyToPane(view, {"<rect", "<a><rect"}), IsSyntaxDraft());
  EXPECT_THAT(ApplyToPane(view, {"x=\"1\"", "x=\"12\""}), IsAccepted());
  EXPECT_THAT(ApplyToPane(view, {"x=\"12\"", "x=\"123\""}), IsLimitDraft());
  EXPECT_THAT(view.document().querySelector("#r")->getAttribute("x"), Optional(Eq("12")));
}

/// A draft that is over the limit gets another try as soon as there is room, also if the change
/// that makes the room is not valid itself.
class DraftWithoutRoomTest : public testing::Test {
protected:
  /// Fill the room with a draft that is not valid, and make \p edit, which does not fit then.
  void editWithoutRoom(const TextEdit& edit) {
    EXPECT_THAT(ApplyToPane(view_, {"<circle", "<circle " + longWord_}), IsSyntaxDraft());
    EXPECT_THAT(ApplyToPane(view_, edit), IsLimitDraft());
    EXPECT_TRUE(view_.hasLimitError());
  }

  /// Make room. The first draft is still not valid.
  void makeRoom() { EXPECT_THAT(ApplyToPane(view_, {longWord_, "b"}), IsSyntaxDraft()); }

  static SourceView::Options optionsWithRoom(std::size_t maximumSourceSize) {
    SourceView::Options options;
    options.maximumSourceSize = maximumSourceSize;
    return options;
  }

  const std::string longWord_ = std::string(20, 'b');
  const std::string source_ = InSvg("<circle/><g/><path/>");
  SourceView view_ = OpenView(source_, optionsWithRoom(source_.size() + 30));
};

TEST_F(DraftWithoutRoomTest, GetsItsOwnErrorOnceThereIsRoom) {
  editWithoutRoom({"<g/>", "<g k=\"123456789\" l/>"});
  makeRoom();
  EXPECT_FALSE(view_.hasLimitError());
  EXPECT_THAT(view_.drafts().entries(), SizeIs(2));
  EXPECT_THAT(view_.latestDiagnostic(),
              Optional(Field(&ParseDiagnostic::reason,
                             Not(Eq("Source text exceeds maximum configured size")))));
}

TEST_F(DraftWithoutRoomTest, IsAcceptedOnceThereIsRoom) {
  editWithoutRoom({"<g/>", "<g k=\"1234567890\"/>"});
  makeRoom();
  EXPECT_FALSE(view_.hasLimitError());
  EXPECT_THAT(view_.document().querySelector("g")->getAttribute("k"), Optional(Eq("1234567890")));
  EXPECT_THAT(view_.drafts().entries(), SizeIs(1));
}

/// The text of the pane is too large. A draft that would fit without the other one stays a draft.
TEST_F(DraftWithoutRoomTest, IsNotAcceptedWithoutRoomForBothDrafts) {
  editWithoutRoom({"<g/>", "<g k=\"1234567890\"/>"});
  EXPECT_THAT(view_.retryDrafts(), Eq(0u));
  EXPECT_TRUE(view_.hasLimitError());
  EXPECT_THAT(view_.sourceText(), Eq(source_));
  EXPECT_THAT(view_.drafts().entries(), SizeIs(2));
}

/// Another limit still stops a draft once there is room for its text.
TEST(SourceSizeLimit, DoesNotHideAnotherLimit) {
  const std::string source = InSvg("<circle/><g/><path/>");
  SourceView::Options options = OptionsWith(Limit::Nodes, SmallestLimit(source, Limit::Nodes));
  options.maximumSourceSize = source.size() + 10;
  SourceView view = OpenView(source, options);
  EXPECT_THAT(ApplyToPane(view, {"<circle", "<circle bbbbbb"}), IsSyntaxDraft());
  EXPECT_THAT(ApplyToPane(view, {"<g/>", "<g/><a/><a/>"}), IsLimitDraft());

  EXPECT_THAT(ApplyToPane(view, {"bbbbbb", "b"}), IsSyntaxDraft());

  EXPECT_TRUE(view.hasLimitError());
  EXPECT_THAT(view.latestDiagnostic(),
              Optional(Field(&ParseDiagnostic::kind, Eq(DiagnosticKind::NodeLimit))));
}

/// How a user types two drafts.
struct TypingCase {
  std::string name;
  bool longerFirst = false;
  bool whileTyping = false;

  friend std::ostream& operator<<(std::ostream& os, const TypingCase& param) {
    return os << param.name;
  }
};

/// One draft is too long for the accepted text, and another one is shorter than the text it
/// replaces and not valid. The pane has room for both together.
class DraftsThatFitTogetherTest : public testing::TestWithParam<TypingCase> {
protected:
  /// Type \p longer and \ref shorter_ in the order of the case.
  void typeBoth(const TextEdit& longer) {
    const bool whileTyping = GetParam().whileTyping;
    if (GetParam().longerFirst) {
      EXPECT_THAT(ApplyToPane(view_, longer, whileTyping), IsLimitDraft());
    }
    EXPECT_THAT(ApplyToPane(view_, shorter_, whileTyping), IsSyntaxDraft());
    if (!GetParam().longerFirst) {
      EXPECT_THAT(ApplyToPane(view_, longer, whileTyping), IsSyntaxDraft());
    }
    EXPECT_FALSE(view_.hasLimitError());
    if (whileTyping) {
      (void)view_.retryDrafts();
      EXPECT_FALSE(view_.hasLimitError());
    }
  }

  /// The error of a new document with \p edit in the text.
  std::string errorOf(const TextEdit& edit) const {
    const std::optional<ParseDiagnostic> error = OpenError(ApplyToText(source_, edit));
    return error.has_value() ? error->reason.str() : "";
  }

  static SourceView OpenWithLittleRoom(const std::string& source) {
    SourceView::Options options;
    options.maximumSourceSize = source.size() + 10;
    return OpenView(source, options);
  }

  const TextEdit shorter_{"<path id=\"123456789012345678901234567890\"/>", "<path b/>"};
  const TextEdit longer_{"<g/>", "<g k=\"12345678901234567890\"/>"};
  const TextEdit longerAndBroken_{"<g/>", "<g>12345678901234567890&#65d</g>"};
  const std::string source_ = InSvg("<circle/><a/><defs>" + shorter_.needle + "</defs><a/><g/>");
  SourceView view_ = OpenWithLittleRoom(source_);
};

TEST_P(DraftsThatFitTogetherTest, HaveNoErrorBecauseOfTheSize) {
  typeBoth(longer_);
  EXPECT_THAT(view_.sourceText(), Eq(source_));
  ASSERT_THAT(view_.drafts().entries(), SizeIs(2));
  for (const SourceDraft& draft : view_.drafts().entries()) {
    EXPECT_THAT(draft.diagnostic.reason.str(), Eq(errorOf(shorter_))) << draft.text;
  }
}

TEST_P(DraftsThatFitTogetherTest, ShowTheirOwnErrors) {
  ASSERT_THAT(errorOf(shorter_), Not(Eq(errorOf(longerAndBroken_))));
  typeBoth(longerAndBroken_);
  EXPECT_THAT(view_.sourceText(), Eq(source_));
  ASSERT_THAT(view_.drafts().entries(), SizeIs(2));
  EXPECT_THAT(view_.drafts().entries().front().diagnostic.reason.str(), Eq(errorOf(shorter_)));
  EXPECT_THAT(view_.drafts().entries().back().diagnostic.reason.str(),
              Eq(errorOf(longerAndBroken_)));
}

/// A third draft is not valid, so that the whole text cannot be accepted at once.
TEST_P(DraftsThatFitTogetherTest, AreAcceptedOnceTheShorterOneIsValid) {
  const TextEdit other{"<circle/>", "<circle b/>"};
  EXPECT_THAT(ApplyToPane(view_, other), IsSyntaxDraft());
  typeBoth(longer_);

  EXPECT_THAT(ApplyToPane(view_, {"<path b/>", "<path/>"}), IsAccepted());

  const std::string expected =
      ApplyToText(ApplyToText(source_, longer_), {shorter_.needle, "<path/>"});
  EXPECT_THAT(view_.sourceText(), Eq(expected));
  EXPECT_THAT(view_.paneText(), Eq(ApplyToText(expected, other)));
  EXPECT_THAT(view_.drafts().entries(), SizeIs(1));
  EXPECT_FALSE(view_.hasLimitError());
}

/// Taking back the edit that made the room gives a text that is too large.
TEST_P(DraftsThatFitTogetherTest, HaveALimitErrorWithoutTheShorterOne) {
  typeBoth(longer_);

  EXPECT_THAT(ApplyToPane(view_, {shorter_.replacement, shorter_.needle}), IsLimitDraft());

  EXPECT_TRUE(view_.hasLimitError());
  EXPECT_THAT(view_.retryDrafts(), Eq(0u));
  EXPECT_TRUE(view_.hasLimitError());
  EXPECT_THAT(view_.paneText(), Eq(ApplyToText(source_, longer_)));
  view_.clearLimitDrafts();
  EXPECT_THAT(view_.paneText(), Eq(source_));
}

/// Without the drafts over a limit, the text of the pane fits, whatever is left.
TEST_P(DraftsThatFitTogetherTest, LeaveATextThatFitsWithoutTheDraftsOverALimit) {
  typeBoth(longer_);
  EXPECT_THAT(ApplyToPane(view_, {"<circle/>", "<circle k=\"" + std::string(40, '1') + "\"/>"}),
              IsLimitDraft());
  EXPECT_THAT(ApplyToPane(view_, {shorter_.replacement, shorter_.needle}), IsLimitDraft());

  view_.clearLimitDrafts();

  EXPECT_FALSE(view_.hasLimitError());
  EXPECT_THAT(view_.paneSize(), testing::Le(view_.maximumSourceSize()));
  EXPECT_THAT(view_.sourceText(), Eq(source_));
}

INSTANTIATE_TEST_SUITE_P(Orders, DraftsThatFitTogetherTest,
                         testing::Values(TypingCase{"LongerFirst", true, false},
                                         TypingCase{"ShorterFirst", false, false},
                                         TypingCase{"LongerFirstWhileTyping", true, true},
                                         TypingCase{"ShorterFirstWhileTyping", false, true}),
                         CaseName<testing::TestParamInfo<TypingCase>>);

SourceView::Options OptionsWithSize(std::size_t maximumSourceSize) {
  SourceView::Options options;
  options.maximumSourceSize = maximumSourceSize;
  return options;
}

/// A long draft that is not valid needs all of the bytes that one retry may read. The draft that
/// waits for room comes first.
TEST(SourceSizeLimit, TriesAWaitingDraftBeforeABrokenOne) {
  const std::string source = InSvg("<circle/><g/><path/>");
  SourceView view = OpenView(source, OptionsWithSize(source.size() + 2400));
  const std::string longWord(2300, 'b');
  const TextEdit valid{"<g/>", "<g k=\"" + std::string(200, '1') + "\"/>"};
  EXPECT_THAT(ApplyToPane(view, {"<circle", "<circle " + longWord}), IsSyntaxDraft());
  EXPECT_THAT(ApplyToPane(view, valid), IsLimitDraft());

  EXPECT_THAT(ApplyToPane(view, {longWord, longWord.substr(200)}), IsSyntaxDraft());

  EXPECT_THAT(view.sourceText(), Eq(ApplyToText(source, valid)));
  EXPECT_THAT(view.drafts().entries(), SizeIs(1));
}

/// A long draft without room can only be refused. A short draft that has room comes first, although
/// it is behind the long one.
TEST(SourceSizeLimit, TriesADraftWithRoomBeforeALongerOne) {
  const std::string longId = " id=\"" + std::string(3000, 'i') + "\"";
  const std::string spare = "<c id=\"" + std::string(30, 'i') + "\"/>";
  const std::string source = InSvg("<path" + longId + "/><a/><g/><a/><rect/><a/>" + spare);
  const TextEdit valid{"<rect/>", "<rect k=\"12345678901234567890\"/>"};
  SourceView view = OpenView(source, OptionsWithSize(source.size() + 10));
  EXPECT_THAT(ApplyToPane(view, {longId, " b"}), IsSyntaxDraft());
  EXPECT_THAT(ApplyToPane(view, {"<g/>", "<g k=\"" + std::string(2900, '1') + "\"/>"}),
              IsSyntaxDraft());
  EXPECT_THAT(ApplyToPane(view, valid), IsSyntaxDraft());
  const std::size_t start = source.find(spare);
  EXPECT_THAT(view.applyAcceptedDocumentEdit(start, start + spare.size(), ""), IsAccepted());

  EXPECT_THAT(view.retryDrafts(), Eq(1u));

  EXPECT_THAT(view.sourceText(), Eq(ApplyToText(ApplyToText(source, {spare, ""}), valid)));
  EXPECT_THAT(view.drafts().entries(), SizeIs(2));
}

/// The text of the pane is too large, and a draft has too many nodes as well.
TEST(SourceSizeLimit, IsReportedNextToAnotherLimit) {
  const std::string source = InSvg("<circle/><a/><path id=\"12345678901234567890\"/><a/><g/>");
  SourceView::Options options = OptionsWith(Limit::Nodes, SmallestLimit(source, Limit::Nodes));
  options.maximumSourceSize = source.size() + 10;
  SourceView view = OpenView(source, options);
  const TextEdit shorter{" id=\"12345678901234567890\"", " b"};
  EXPECT_THAT(ApplyToPane(view, shorter), IsSyntaxDraft());
  EXPECT_THAT(ApplyToPane(view, {"<circle/>", "<circle k=\"1234567890\" b/>"}), IsSyntaxDraft());
  EXPECT_THAT(ApplyToPane(view, {"<g/>", "<g/><b/>"}), IsLimitDraft());
  EXPECT_THAT(view.latestDiagnostic(),
              Optional(Field(&ParseDiagnostic::kind, Eq(DiagnosticKind::NodeLimit))));

  EXPECT_THAT(ApplyToPane(view, {shorter.replacement, shorter.needle}), IsLimitDraft());

  EXPECT_THAT(view.latestDiagnostic(),
              Optional(Field(&ParseDiagnostic::kind, Eq(DiagnosticKind::SourceSizeLimit))));
}

/// The change on the canvas leaves fewer nodes and more text, so that the draft fits into one limit
/// and not into the other one.
TEST(SourceSizeLimit, WaitingDraftLosesTheErrorOfAnotherLimit) {
  const std::string source =
      InSvg("<path id=\"12345678901234567890\"/><text id=\"t\"><a/><a/></text><rect/><g/>");
  SourceView::Options options = OptionsWith(Limit::Nodes, SmallestLimit(source, Limit::Nodes));
  options.maximumSourceSize = source.size() + 10;
  SourceView view = OpenView(source, options);
  EXPECT_THAT(ApplyToPane(view, {" id=\"12345678901234567890\"", " b"}), IsSyntaxDraft());
  EXPECT_THAT(ApplyToPane(view, {"<g/>", "<g/><b/>"}), IsLimitDraft());

  EXPECT_THAT(Find(view.document(), "#t").setTextContent("12345678901234567"), Succeeds());

  EXPECT_THAT(view.drafts().entries(), SizeIs(2));
  EXPECT_FALSE(view.hasLimitError());
  EXPECT_THAT(view.latestDiagnostic(),
              Optional(Field(&ParseDiagnostic::kind, Eq(DiagnosticKind::General))));
  EXPECT_TRUE(view.hasDeferredDraftRetry());
}

/// The order in which the user types the start tag and the end tag of an element.
struct TagOrder {
  std::string name;
  bool endTagFirst = false;
  bool whileTyping = false;

  friend std::ostream& operator<<(std::ostream& os, const TagOrder& param) {
    return os << param.name;
  }
};

/// Two drafts are the start tag and the end tag of an element. Only both together are valid, and
/// then the text is over a limit.
class DraftsOfOneElementTest : public testing::TestWithParam<TagOrder> {
protected:
  SourceView typeBoth(const SourceView::Options& options) const {
    SourceView view = OpenView(source_, options);
    const TextEdit& first = GetParam().endTagFirst ? endTag_ : startTag_;
    const TextEdit& second = GetParam().endTagFirst ? startTag_ : endTag_;
    for (const TextEdit& edit : {first, second}) {
      EXPECT_TRUE(ApplyToPane(view, edit, GetParam().whileTyping).keptAsDraft) << edit.replacement;
    }
    if (GetParam().whileTyping) {
      EXPECT_THAT(view.retryDrafts(), Eq(0u));
    }
    return view;
  }

  const TextEdit startTag_{"<a/>", "<g><a/>"};
  const TextEdit endTag_{"<path/>", "<path/></g>"};
  const std::string source_ = InSvg("<rect id=\"r\" x=\"123456789012345\"/><a/><circle/><path/>");
  const std::string result_ = ApplyToText(ApplyToText(source_, startTag_), endTag_);
};

TEST_P(DraftsOfOneElementTest, HaveALimitErrorUntilThereIsRoom) {
  const SourceView::Options options =
      OptionsWith(Limit::Nodes, SmallestLimit(result_, Limit::Nodes) - 1);
  SourceView view = typeBoth(options);
  EXPECT_THAT(view.drafts().entries(), SizeIs(2));
  EXPECT_TRUE(view.hasLimitError());

  EXPECT_THAT(Find(view.document(), "#r").setAttribute("x", "2"), Succeeds());
  EXPECT_TRUE(view.hasLimitError() || view.hasDeferredDraftRetry());
  EXPECT_THAT(view.retryDrafts(), Eq(0u));
  EXPECT_TRUE(view.hasLimitError());

  Find(view.document(), "#r").remove();
  EXPECT_THAT(view.drafts().entries(), IsEmpty());
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<g><a/><circle/><path/></g>")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0, options), IsEmpty());
}

/// The start tag is changed to one that is not valid. Then nothing is over the limit any more.
TEST_P(DraftsOfOneElementTest, LoseTheLimitErrorWithTheNodesOverTheLimit) {
  SourceView view = typeBoth(OptionsWith(Limit::Nodes, SmallestLimit(result_, Limit::Nodes) - 1));
  ASSERT_TRUE(view.hasLimitError());

  EXPECT_THAT(ApplyToPane(view, {startTag_.replacement, "<g b>"}), IsSyntaxDraft());

  EXPECT_THAT(view.drafts().entries(), SizeIs(2));
  EXPECT_FALSE(view.hasLimitError());
}

/// The pane has room for all drafts, because one of them is short and not valid. The accepted text
/// has room for the element only after a change on the canvas.
TEST_P(DraftsOfOneElementTest, AreAcceptedOnceThereIsRoomForTheirText) {
  const TextEdit shorter{" y=\"123456789012345\"", " b"};
  const std::string source =
      InSvg("<rect id=\"r\" x=\"123456789012345\"/><image" + shorter.needle + "/><defs>" +
            startTag_.needle + "<circle/>" + endTag_.needle + "</defs>");
  SourceView view = OpenView(source, OptionsWithSize(source.size() + 5));
  EXPECT_THAT(ApplyToPane(view, shorter), IsSyntaxDraft());
  for (const TextEdit& edit :
       GetParam().endTagFirst ? std::vector{endTag_, startTag_} : std::vector{startTag_, endTag_}) {
    EXPECT_THAT(ApplyToPane(view, edit, GetParam().whileTyping), IsSyntaxDraft());
  }
  EXPECT_THAT(view.retryDrafts(), Eq(0u));
  EXPECT_FALSE(view.hasLimitError());

  Find(view.document(), "#r").removeAttribute("x");

  EXPECT_THAT(view.sourceText(), Eq(InSvg("<rect id=\"r\"/><image" + shorter.needle +
                                          "/><defs><g><a/><circle/><path/></g></defs>")));
  EXPECT_THAT(view.drafts().entries(), SizeIs(1));
}

INSTANTIATE_TEST_SUITE_P(Orders, DraftsOfOneElementTest,
                         testing::Values(TagOrder{"StartTagFirst", false, false},
                                         TagOrder{"EndTagFirst", true, false},
                                         TagOrder{"StartTagFirstWhileTyping", false, true},
                                         TagOrder{"EndTagFirstWhileTyping", true, true}),
                         CaseName<testing::TestParamInfo<TagOrder>>);

/// A large draft that waits for room is not read again if the accepted text did not get shorter.
TEST(SourceSizeLimit, WaitingDraftIsNotReadWithoutMoreRoom) {
  const std::string longId = " id=\"" + std::string(2000, 'i') + "\"";
  const std::string source = InSvg("<path" + longId + "/><a/><rect id=\"r\" x=\"1\"/><a/><g/>");
  SourceView view = OpenView(source, OptionsWithSize(source.size() + 10));
  EXPECT_THAT(ApplyToPane(view, {longId, " b"}), IsSyntaxDraft());
  EXPECT_THAT(ApplyToPane(view, {"<g/>", "<g k=\"" + std::string(1000, '1') + "\"/>"}),
              IsSyntaxDraft());

  for (const char* const x : {"2", "3"}) {
    view.resetBytesReadForTesting();
    EXPECT_THAT(Find(view.document(), "#r").setAttribute("x", x), Succeeds());
    EXPECT_THAT(view.bytesReadForTesting(), testing::Lt(1000u));
  }
  EXPECT_THAT(view.drafts().entries(), SizeIs(2));
}

/// An edit of the accepted text can make room for a draft with too many nodes.
TEST(SourceSizeLimit, DraftWaitsForARetryAfterAnEditOfTheAcceptedText) {
  const std::string source = InSvg("<a/><rect/><g/>");
  SourceView view = OpenAt(source, Limit::Nodes, SmallestLimit(source, Limit::Nodes));
  EXPECT_THAT(ApplyToPane(view, {"<g/>", "<g/><b/>"}), IsLimitDraft());
  EXPECT_FALSE(view.hasDeferredDraftRetry());
  const std::size_t start = source.find("<a/>");

  EXPECT_THAT(view.applyAcceptedDocumentEdit(start, start + 4, ""), IsAccepted());

  EXPECT_TRUE(view.hasDeferredDraftRetry());
  EXPECT_THAT(view.retryDrafts(), Eq(1u));
  EXPECT_FALSE(view.hasLimitError());
}

/// Changes on the canvas change the accepted text, which has to fit without the drafts as well.
TEST(SourceSizeLimit, CountsTheAcceptedTextOfCanvasEdits) {
  const std::string source = InSvg("<rect id=\"r\" x=\"1\"/><path id=\"12345678901234567890\"/>");
  SourceView::Options options;
  options.maximumSourceSize = source.size() + 4;
  SourceView view = OpenView(source, options);
  EXPECT_THAT(ApplyToPane(view, {" id=\"12345678901234567890\"", " b"}), IsSyntaxDraft());

  EXPECT_THAT(Find(view.document(), "#r").setAttribute("x", "1234567890"), Not(Succeeds()));
  EXPECT_THAT(view.sourceText(), Eq(source));

  EXPECT_THAT(Find(view.document(), "#r").setAttribute("x", "12345"), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(ApplyToText(source, {"x=\"1\"", "x=\"12345\""})));
}

/// An edit of the accepted text can make room, too.
TEST(SourceSizeLimit, EndsWithAnEditOfTheAcceptedText) {
  const std::string source = InSvg("<rect id=\"1234567890\"/><a/><g/>");
  SourceView::Options options;
  options.maximumSourceSize = source.size() + 10;
  SourceView view = OpenView(source, options);
  EXPECT_THAT(ApplyToPane(view, {"<g/>", "<g k=\"1234567890\"/>"}), IsLimitDraft());
  const std::size_t start = source.find("1234567890");

  EXPECT_THAT(view.applyAcceptedDocumentEdit(start, start + 10, "r"), IsAccepted());

  EXPECT_FALSE(view.hasLimitError());
  EXPECT_THAT(view.retryDrafts(), Eq(1u));
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<rect id=\"r\"/><a/><g k=\"1234567890\"/>")));
}

/// Whoever typed too much can still make changes on the canvas that do not add text.
TEST(SourceSizeLimit, AllowsCanvasEditsThatAddNoText) {
  const std::string source = InSvg("<rect id=\"r\" x=\"1\"/><circle id=\"c\" r=\"2\"/>");
  SourceView::Options options;
  options.maximumSourceSize = source.size() + 4;
  SourceView view = OpenView(source, options);
  const std::string longValue(200, '2');
  EXPECT_THAT(ApplyToPane(view, {"x=\"1\"", "x=\"" + longValue + "\""}), IsLimitDraft());
  SVGDocument& document = view.document();
  EXPECT_THAT(Find(document, "#c").setAttribute("r", "3"), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(ApplyToText(source, {"r=\"2\"", "r=\"3\""})));
  EXPECT_THAT(document.svgElement().removeChild(Find(document, "#c")), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<rect id=\"r\" x=\"1\"/>")));
  EXPECT_THAT(view.paneText(), Eq(InSvg("<rect id=\"r\" x=\"" + longValue + "\"/>")));
}

/// A source that is as long as allowed can get other text of the same length, or less text.
TEST(SourceSizeLimit, AllowsCanvasEditsThatFitExactly) {
  const std::string source = InSvg("<rect id=\"r\" x=\"10\"/>");
  SourceView::Options options;
  options.maximumSourceSize = source.size();
  SourceView view = OpenView(source, options);
  SVGElement rect = Find(view.document(), "#r");
  const ViewState before = StateOf(view);

  EXPECT_THAT(rect.setAttribute("x", "100"), Not(Succeeds()));
  EXPECT_THAT(StateOf(view), Eq(before));
  EXPECT_THAT(rect.getAttribute("x"), Optional(Eq("10")));

  EXPECT_THAT(rect.setAttribute("x", "20"), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(ApplyToText(source, {"10", "20"})));
  rect.removeAttribute("x");
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<rect id=\"r\"/>")));
  EXPECT_THAT(rect.setAttribute("x", "30"), Succeeds());
  EXPECT_THAT(view.sourceText(), SizeIs(options.maximumSourceSize));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
}

}  // namespace
}  // namespace donner::svg::source
