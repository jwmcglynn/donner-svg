/// @file
/// Edits of comments, CDATA sections, processing instructions, tag names and texts next to each
/// other. The nodes around the edit stay the same.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;
using testing::Optional;

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

xml::XMLNode XmlNode(const SVGElement& element) {
  return xml::XMLNode::TryCast(element.entityHandle()).value();
}

struct MarkupCase {
  std::string name;
  std::string content;  ///< Content of an element, followed by `<rect/>`.
  std::vector<TextEdit> edits;
  std::vector<std::string> values;  ///< Values of the nodes in the content afterwards.

  friend std::ostream& operator<<(std::ostream& os, const MarkupCase& param) {
    return os << param.name;
  }
};

class MarkupNodeTest : public testing::TestWithParam<MarkupCase> {};

TEST_P(MarkupNodeTest, IsReadAndTheRestStays) {
  SourceView view = OpenView(InSvg("<g id=\"g\">" + GetParam().content + "</g><rect/>"));
  const SVGElement group = Find(view.document(), "#g");
  const SVGElement rect = Find(view.document(), "rect");

  SourceEditResult last;
  for (const TextEdit& edit : GetParam().edits) {
    last = ApplyToPane(view, edit);
  }

  EXPECT_THAT(last, IsAccepted());
  EXPECT_THAT(view.drafts().entries(), IsEmpty());
  EXPECT_THAT(Find(view.document(), "#g"), IsElement(group));
  EXPECT_THAT(Find(view.document(), "rect"), IsElement(rect));
  std::vector<std::string> values;
  for (auto child = XmlNode(group).firstChild(); child; child = child->nextSibling()) {
    values.push_back(child->tagName().toString() + ":" + std::string(child->value().value_or("")));
  }
  EXPECT_THAT(values, Eq(GetParam().values));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Nodes, MarkupNodeTest,
    testing::Values(
        MarkupCase{"CData", "<![CDATA[x < y]]>", {{"x < y", "a & b"}}, {":a & b"}},
        MarkupCase{"CDataBehindText", "one<![CDATA[two]]>", {{"two", "TWO"}}, {":one", ":TWO"}},
        MarkupCase{"Comment", "<!-- note -->", {{"note", "<new>"}}, {": <new> "}},
        MarkupCase{"Instruction", "<?target old?>", {{"old", "new"}}, {"target:new"}},
        MarkupCase{"InstructionTarget", "<?target old?>", {{"target", "other"}}, {"other:old"}},
        MarkupCase{"InstructionTargetAndValue",
                   "<?target old?>",
                   {{"target old", "other new"}},
                   {"other:new"}},
        MarkupCase{"CommentSplitInTwo", "<!--hello-->", {{"hello", "a--><!--b"}}, {":a", ":b"}},
        MarkupCase{"CDataSplitInTwo",
                   "<![CDATA[hello]]>",
                   {{"hello", "a]]>b<![CDATA[c"}},
                   {":a", ":b", ":c"}},
        MarkupCase{"CommentsAroundNewElement",
                   "<path/>",
                   {{"<path/>", "<!--before--><line/><!--after-->"}},
                   {":before", "line:", ":after"}},
        MarkupCase{"InstructionsAroundNewElement",
                   "<path/>",
                   {{"<path/>", "<?before x?><line/><?after x?>"}},
                   {"before:x", "line:", "after:x"}},
        MarkupCase{"CDataAndNewElement",
                   "<path/>",
                   {{"<path/>", "<![CDATA[raw]]><line/>"}},
                   {":raw", "line:"}},
        MarkupCase{"CommentEndRetyped",
                   "<!--a--><path/>",
                   {{"-->", "--"}, {"a--", "a-->"}},
                   {":a", "path:"}},
        MarkupCase{"CDataEndRetyped",
                   "<![CDATA[a]]><path/>",
                   {{"]]>", "]"}, {"a]", "a]]>"}},
                   {":a", "path:"}},
        MarkupCase{"InstructionEndRetyped",
                   "<?p a?><path/>",
                   {{"?>", ""}, {"a<", "a?><"}},
                   {"p:a", "path:"}},
        MarkupCase{"CDataEndInCData",
                   "<![CDATA[d]]><path/>",
                   {{"d]]>", "raw]]>tail"}},
                   {":raw", ":tail", "path:"}},
        MarkupCase{
            "TwoDashesInComment", "<!--c--><path/>", {{"c-->", "c -- -->"}}, {":c -- ", "path:"}},
        MarkupCase{"ElementCommentedOut",
                   "<line/><path/>",
                   {{"<line/>", "<!--<line/>-->"}},
                   {":<line/>", "path:"}},
        MarkupCase{"ElementCommentedIn",
                   "<!--<line/>--><path/>",
                   {{"<!--<line/>-->", "<line/>"}},
                   {"line:", "path:"}}),
    [](const testing::TestParamInfo<MarkupCase>& info) { return info.param.name; });

struct BrokenCase {
  std::string name;
  TextEdit edit;

  friend std::ostream& operator<<(std::ostream& os, const BrokenCase& param) {
    return os << param.name;
  }
};

class BrokenMarkupTest : public testing::TestWithParam<BrokenCase> {};

/// The document keeps the last valid text, and the opposite edit removes the draft.
TEST_P(BrokenMarkupTest, StaysADraft) {
  SourceView view = OpenView(InSvg("<!--c--><![CDATA[d]]><?p i?><rect/>"));
  const ViewState before = StateOf(view);

  EXPECT_THAT(ApplyToPane(view, GetParam().edit), IsSyntaxDraft());
  EXPECT_THAT(view.sourceText(), Eq(before.sourceText));
  EXPECT_THAT(DescribeRanges(view), Eq(before.ranges));
  EXPECT_THAT(view.paneText(), Eq(ApplyToText(before.paneText, GetParam().edit)));

  EXPECT_THAT(ApplyToPane(view, {GetParam().edit.replacement, GetParam().edit.needle}),
              IsAccepted());
  EXPECT_THAT(view.paneText(), Eq(before.paneText));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
  EXPECT_THAT(DifferencesInNodes(view), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Edits, BrokenMarkupTest,
                         testing::Values(BrokenCase{"CommentWithoutEnd", {"c-->", "c"}},
                                         BrokenCase{"InstructionWithoutEnd", {"i?>", "i"}},
                                         BrokenCase{"InstructionNamedXml", {"p i", "xml i"}}),
                         [](const testing::TestParamInfo<BrokenCase>& info) {
                           return info.param.name;
                         });

struct OutsideCase {
  std::string name;
  std::string before;
  std::string after;
  TextEdit edit;

  friend std::ostream& operator<<(std::ostream& os, const OutsideCase& param) {
    return os << param.name;
  }
};

class OutsideTheRootTest : public testing::TestWithParam<OutsideCase> {};

TEST_P(OutsideTheRootTest, IsReadAndTheElementsStay) {
  SourceView view = OpenView(GetParam().before + InSvg("<rect/>") + GetParam().after);
  const SVGElement root = view.document().svgElement();
  const SVGElement rect = Find(view.document(), "rect");

  EXPECT_THAT(ApplyToPane(view, GetParam().edit), IsAccepted());

  EXPECT_THAT(view.document().svgElement(), IsElement(root));
  EXPECT_THAT(Find(view.document(), "rect"), IsElement(rect));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Edits, OutsideTheRootTest,
    testing::Values(
        OutsideCase{"CommentBehind", "", "<!--tail-->", {"tail", "TAIL"}},
        OutsideCase{"NewCommentAtTheEnd", "", "", {"</svg>", "</svg>\n<!-- trailing -->"}},
        OutsideCase{"SecondCommentAtTheEnd", "", "<!--a-->", {"<!--a-->", "<!--a--><!--b-->"}},
        OutsideCase{"RemovedCommentBehind", "", "<!--tail-->", {"<!--tail-->", ""}},
        OutsideCase{"CommentInFront", "<!--head-->", "", {"head", "HEAD"}},
        OutsideCase{"NewInstructionInFront", "<!--a-->", "", {"<!--a-->", "<!--a--><?p i?>"}},
        OutsideCase{"LineBreakAtTheEnd", "", "", {"</svg>", "</svg>\n"}}),
    [](const testing::TestParamInfo<OutsideCase>& info) { return info.param.name; });

struct RenameCase {
  std::string name;
  std::string content;  ///< May have an element with the ID `child`.
  std::vector<TextEdit> edits;
  std::string selector;  ///< Matches the renamed element afterwards.

  friend std::ostream& operator<<(std::ostream& os, const RenameCase& param) {
    return os << param.name;
  }
};

class RenameTest : public testing::TestWithParam<RenameCase> {};

/// The child stays the same, and an edit of its attribute reaches it.
TEST_P(RenameTest, KeepsTheChildren) {
  SourceView view = OpenView(InSvg(GetParam().content));
  const std::optional<SVGElement> child = view.document().querySelector("#child");

  SourceEditResult last;
  for (const TextEdit& edit : GetParam().edits) {
    last = ApplyToPane(view, edit);
  }

  EXPECT_THAT(last, IsAccepted());
  EXPECT_THAT(view.drafts().entries(), IsEmpty());
  EXPECT_THAT(view.document().querySelector(GetParam().selector), testing::Ne(std::nullopt));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
  if (child) {
    EXPECT_THAT(view.document().querySelector("#child"), Optional(IsElement(*child)));
    EXPECT_THAT(ApplyToPane(view, {"x=\"1\"", "x=\"7\""}), IsAccepted());
    EXPECT_THAT(child->getAttribute("x"), Optional(Eq("7")));
  }
}

INSTANTIATE_TEST_SUITE_P(
    Orders, RenameTest,
    testing::Values(
        RenameCase{"OpeningTagFirst",
                   "<g><rect id=\"child\" x=\"1\"/></g>",
                   {{"<g>", "<a>"}, {"</g>", "</a>"}},
                   "a > rect"},
        RenameCase{"ClosingTagFirst",
                   "<g><rect id=\"child\" x=\"1\"/></g>",
                   {{"</g>", "</a>"}, {"<g>", "<a>"}},
                   "a > rect"},
        RenameCase{"BothTagsInOneEdit",
                   "<g><rect id=\"child\" x=\"1\"/></g>",
                   {{"<g><rect id=\"child\" x=\"1\"/></g>", "<a><rect id=\"child\" x=\"1\"/></a>"}},
                   "a > rect"},
        RenameCase{"WithId",
                   "<g id=\"group\"><rect id=\"child\" x=\"1\"/></g>",
                   {{"</g>", "</a>"}, {"<g", "<a"}},
                   "a#group > rect"},
        RenameCase{"ChildBehindComment",
                   "<g><!--note--><rect id=\"child\" x=\"1\"/></g>",
                   {{"</g>", "</a>"}, {"<g>", "<a>"}},
                   "a > rect"},
        RenameCase{"Nested",
                   "<g><g class=\"n\"><rect id=\"child\" x=\"1\"/></g></g>",
                   {{"</g></g>", "</a></g>"}, {"<g class", "<a class"}},
                   "g > a > rect"},
        RenameCase{"WithNewText",
                   "<g><rect id=\"child\" x=\"1\"/></g><path/>",
                   {{"</g>", "</a>"}, {"<g>", "<a>text"}},
                   "a > rect"},
        RenameCase{"SelfClosing", "<g/><path/>", {{"g/>", "a/>"}}, "a"},
        RenameCase{
            "SelfClosingWithNewContent", "<g/><path/>", {{"g/>", "a><rect/></a>"}}, "a > rect"}),
    [](const testing::TestParamInfo<RenameCase>& info) { return info.param.name; });

/// While the name of the root element is changed, the document keeps the old one.
TEST(SourceMarkupEdits, RootNameCanBeChangedAndRestored) {
  SourceView view = OpenView(InSvg("<rect/>"));
  const SVGElement root = view.document().svgElement();
  const ViewState before = StateOf(view);
  EXPECT_THAT(ApplyToPane(view, {"<svg", "<svgX"}), IsSyntaxDraft());
  EXPECT_THAT(view.document().svgElement(), IsElement(root));
  EXPECT_THAT(view.sourceText(), Eq(before.sourceText));
  EXPECT_THAT(ApplyToPane(view, {"<svgX", "<svg"}), IsAccepted());
  EXPECT_THAT(view.drafts().entries(), IsEmpty());
  EXPECT_THAT(view.document().svgElement(), IsElement(root));
  // The text is the opened one again, so the document has no new revision.
  EXPECT_THAT(view.document().handle()->revision(), Eq(before.revision));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
  EXPECT_THAT(DifferencesInNodes(view), IsEmpty());
}

struct TextsCase {
  std::string name;
  std::vector<TextEdit> edits;
  std::string expected;  ///< Text afterwards.

  friend std::ostream& operator<<(std::ostream& os, const TextsCase& param) {
    return os << param.name;
  }
};

/// The elements between three texts are removed on the canvas, so that the texts touch.
class AdjacentTextsTest : public testing::TestWithParam<TextsCase> {};

TEST_P(AdjacentTextsTest, CanBeEdited) {
  SourceView view = OpenView(InSvg("<text>a<tspan/>b<tspan/>c</text><rect/>"));
  Find(view.document(), "tspan").remove();
  Find(view.document(), "tspan").remove();
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<text>abc</text><rect/>")));
  const SVGElement text = Find(view.document(), "text");

  SourceEditResult last;
  for (const TextEdit& edit : GetParam().edits) {
    last = ApplyToPane(view, edit);
  }

  EXPECT_THAT(last, IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<text>" + GetParam().expected + "</text><rect/>")));
  EXPECT_THAT(text.textContent(), Eq(GetParam().expected));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());

  EXPECT_THAT(view.document().svgElement().appendChild(text), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<rect/><text>" + GetParam().expected + "</text>")));
}

INSTANTIATE_TEST_SUITE_P(
    Edits, AdjacentTextsTest,
    testing::Values(TextsCase{"First", {{">a", ">xy"}, {"y", "z"}}, "xzbc"},
                    TextsCase{"Middle", {{"bc", "xyc"}}, "axyc"},
                    TextsCase{"Last", {{"c</", "xy</"}, {"bx", "bz"}}, "abzy"},
                    TextsCase{"AcrossTwo", {{"ab", "x"}}, "xc"},
                    TextsCase{"All", {{"abc", "x"}}, "x"},
                    TextsCase{"Between", {{"bc", "xbc"}}, "axbc"},
                    TextsCase{"MiddleRemoved", {{"bc", "c"}}, "ac"},
                    TextsCase{"MiddleRepaired", {{"bc", "&#;c"}, {"&#;", "xy"}}, "axyc"}),
    [](const testing::TestParamInfo<TextsCase>& info) { return info.param.name; });

/// Text typed directly next to an inserted element belongs to the text.
struct TypedNextToCase {
  std::string name;
  bool elementInFront = false;
  TextEdit edit;
  std::string expected;

  friend std::ostream& operator<<(std::ostream& os, const TypedNextToCase& param) {
    return os << param.name;
  }
};

class TypedNextToInsertedElementTest : public testing::TestWithParam<TypedNextToCase> {};

TEST_P(TypedNextToInsertedElementTest, BelongsToTheText) {
  SourceView view = OpenView(InSvg("<text>ab</text>"));
  xml::XMLNode text = XmlNode(Find(view.document(), "text"));
  xml::XMLDocument tree = view.document().xmlDocument();
  text.insertBefore(xml::XMLNode::CreateElementNode(tree, "tspan"),
                    GetParam().elementInFront ? text.firstChild() : std::nullopt);
  const SVGElement span = Find(view.document(), "tspan");

  EXPECT_THAT(ApplyToPane(view, GetParam().edit), IsAccepted());

  EXPECT_THAT(view.sourceText(), Eq(InSvg("<text>" + GetParam().expected + "</text>")));
  EXPECT_THAT(Find(view.document(), "tspan"), IsElement(span));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Places, TypedNextToInsertedElementTest,
    testing::Values(TypedNextToCase{"BehindTheText", false, {"b<", "bc<"}, "abc<tspan/>"},
                    TypedNextToCase{"InFrontOfTheText", true, {">ab", ">cab"}, "<tspan/>cab"},
                    TypedNextToCase{"BehindTheElement", false, {"/></", "/>c</"}, "ab<tspan/>c"},
                    TypedNextToCase{
                        "InFrontOfTheElement", true, {"<tspan", "c<tspan"}, "c<tspan/>ab"}),
    [](const testing::TestParamInfo<TypedNextToCase>& info) { return info.param.name; });

}  // namespace
}  // namespace donner::svg::source
