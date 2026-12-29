/// @file
/// Positions of nodes, tags and attributes in the source text after edits from both sides.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/ParseDiagnostic.h"
#include "donner/base/parser/LineOffsets.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::AllOf;
using testing::Each;
using testing::ElementsAreArray;
using testing::Eq;
using testing::IsEmpty;
using testing::Ne;
using testing::Not;
using testing::Optional;
using testing::StartsWith;

std::string CaseName(const auto& info) {
  return info.param.name;
}

/// The part of \p source that \p range covers, or an error text.
std::string TextAt(std::string_view source, const std::optional<SourceRange>& range) {
  if (!range || !range->start.offset || !range->end.offset) {
    return "no range";
  }
  const std::size_t start = *range->start.offset;
  const std::size_t end = *range->end.offset;
  if (start > end || end > source.size()) {
    return "range outside the source";
  }
  return std::string(source.substr(start, end - start));
}

std::vector<xml::XMLNode> Children(const xml::XMLNode& node) {
  std::vector<xml::XMLNode> children;
  for (auto child = node.firstChild(); child; child = child->nextSibling()) {
    children.push_back(*child);
  }
  return children;
}

struct ContentCase {
  std::string name;
  std::string content;

  friend std::ostream& operator<<(std::ostream& os, const ContentCase& param) {
    return os << param.name;
  }
};

const std::vector<ContentCase>& Contents() {
  static const std::vector<ContentCase> kContents = {
      {"Empty", ""},
      {"Text", "ab"},
      {"Reference", "&amp;"},
      {"TextWithReference", "a&lt;b"},
      {"CData", "<![CDATA[t]]>"},
      {"Comment", "<!--c-->"},
      {"ProcessingInstruction", "<?p d?>"},
      {"SelfClosingElement", "<e/>"},
      {"EmptyElement", "<e></e>"},
      {"ElementBetweenTexts", "a<e/>b"},
      {"ElementBehindText", "a<e/>"},
      {"ElementBeforeText", "<e/>b"},
      {"CDataBetweenTexts", "a<![CDATA[t]]>b"},
      {"CommentBetweenTexts", "a<!--c-->b"},
      {"Space", " "},
      {"SpacesAroundElement", "a <e/> b"},
      {"LinesWithIndent", "\n  <e/>\n  <e k='1'>\n    t\n  </e>\n"},
      {"MultibyteText", "\xC3\xA9<e/>\xE2\x82\xAC"},
  };
  return kContents;
}

class SourceRangesContentTest : public testing::TestWithParam<ContentCase> {
protected:
  std::string source() const {
    return InSvg("<q id=\"q\" k='v'>" + GetParam().content + "</q><z/>");
  }
};

/// Positions right after opening, compared with the literal text.
TEST_P(SourceRangesContentTest, CoverTheTextOfEachNode) {
  SourceView view = OpenView(source());
  const SVGElement q = view.document().querySelector("#q").value();

  const std::string opening = "<q id=\"q\" k='v'>";
  EXPECT_THAT(TextAt(view.sourceText(), view.nodeRange(q)),
              Eq(opening + GetParam().content + "</q>"));
  EXPECT_THAT(TextAt(view.sourceText(), view.openingTagRange(q)), Eq(opening));
  EXPECT_THAT(TextAt(view.sourceText(), view.valueRange(q)), Eq(GetParam().content));
  EXPECT_THAT(TextAt(view.sourceText(), view.closingTagRange(q)), Eq("</q>"));
  EXPECT_THAT(TextAt(view.sourceText(), view.attributeRange(q, "k")), Eq("k='v'"));
  EXPECT_THAT(TextAt(view.sourceText(), view.attributeValueRange(q, "k")), Eq("v"));

  std::string joined;
  for (const xml::XMLNode& child : Children(*xml::XMLNode::TryCast(q.entityHandle()))) {
    joined += TextAt(view.sourceText(), view.nodeRange(child));
  }
  EXPECT_THAT(joined, Eq(GetParam().content));
}

/// Inserts one or two elements at every place between the nodes and removes them again.
TEST_P(SourceRangesContentTest, FollowInsertionAndRemovalAtEveryPlace) {
  const std::size_t count =
      Children(
          *xml::XMLNode::TryCast(OpenView(source()).document().querySelector("#q")->entityHandle()))
          .size();
  for (std::size_t place = 0; place <= count; ++place) {
    for (const int inserted : {1, 2}) {
      SCOPED_TRACE(testing::Message() << inserted << " at place " << place);
      SourceView view = OpenView(source());
      xml::XMLDocument document = view.document().xmlDocument();
      xml::XMLNode parent =
          *xml::XMLNode::TryCast(view.document().querySelector("#q")->entityHandle());
      const std::vector<xml::XMLNode> children = Children(parent);
      const std::vector<std::string> before = DescribeRanges(view);
      const std::optional<xml::XMLNode> reference =
          place < count ? std::make_optional(children[place]) : std::nullopt;

      std::vector<xml::XMLNode> nodes;
      for (int i = 0; i < inserted; ++i) {
        const std::uint64_t revision = view.document().handle()->revision();
        xml::XMLNode node = xml::XMLNode::CreateElementNode(document, "n");
        node.setAttribute("x", "1");
        parent.insertBefore(node, reference);
        nodes.push_back(node);
        EXPECT_THAT(DifferencesFromFreshParse(view, revision), IsEmpty());
      }
      for (xml::XMLNode& node : nodes) {
        node.remove();
        EXPECT_THAT(view.nodeRange(node), Eq(std::nullopt));
      }

      EXPECT_THAT(view.sourceText(), Eq(source()));
      EXPECT_THAT(DescribeRanges(view), ElementsAreArray(before));
    }
  }
}

/// A new element can be edited in the source at once and is still the same element.
TEST_P(SourceRangesContentTest, FindTheInsertedElementForASourceEdit) {
  SourceView view = OpenView(source());
  xml::XMLDocument document = view.document().xmlDocument();
  xml::XMLNode parent = *xml::XMLNode::TryCast(view.document().querySelector("#q")->entityHandle());
  xml::XMLNode node = xml::XMLNode::CreateElementNode(document, "n");
  node.setAttribute("x", "1");
  parent.insertBefore(node, parent.firstChild());
  const std::uint64_t revision = view.document().handle()->revision();

  EXPECT_THAT(ApplyToPane(view, {"x=\"1\"", "x=\"22\""}), IsAccepted());

  EXPECT_THAT(node.getAttribute("x"), Optional(Eq("22")));
  EXPECT_THAT(TextAt(view.sourceText(), view.nodeRange(node)), Eq("<n x=\"22\"/>"));
  EXPECT_THAT(DifferencesFromFreshParse(view, revision), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Contents, SourceRangesContentTest, testing::ValuesIn(Contents()),
                         CaseName<testing::TestParamInfo<ContentCase>>);

constexpr std::string_view kIndentedSource =
    "<?xml version=\"1.0\"?>\n<!--start-->\n"
    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"120\" height=\"80\">\n"
    "  <g id=\"g\"><rect id=\"a\" x=\"1\"/>some &amp; text<rect id=\"b\" x=\"2\"/></g>\n"
    "  <text id=\"t\">one<tspan id=\"s\">two</tspan></text>\n"
    "  <circle id=\"c\" r=\"3\"/>\n"
    "</svg>\n<!--end-->\n";

struct EditsCase {
  std::string name;
  std::vector<TextEdit> edits;
  /// False if only the source changes. The revision may stay the same then.
  bool changesDocument = true;

  friend std::ostream& operator<<(std::ostream& os, const EditsCase& param) {
    return os << param.name;
  }
};

class SourceRangesEditsTest : public testing::TestWithParam<EditsCase> {};

/// Compares after each edit, so an error cannot hide behind a later edit.
TEST_P(SourceRangesEditsTest, FollowEachSourceEdit) {
  SourceView view = OpenView(kIndentedSource);
  std::string expected(kIndentedSource);
  for (const TextEdit& edit : GetParam().edits) {
    SCOPED_TRACE(edit.needle + " -> " + edit.replacement);
    const std::uint64_t revision =
        GetParam().changesDocument ? view.document().handle()->revision() : 0;
    EXPECT_THAT(ApplyToPane(view, edit), IsAccepted());
    expected = ApplyToText(expected, edit);
    EXPECT_THAT(view.sourceText(), Eq(expected));
    EXPECT_THAT(DifferencesAfterSourceEdits(view, revision), IsEmpty());
  }
}

INSTANTIATE_TEST_SUITE_P(
    Edits, SourceRangesEditsTest,
    testing::Values(
        EditsCase{"LongerAttributeValue", {{"x=\"1\"", "x=\"1000\""}}},
        EditsCase{"EmptyAttributeValue", {{"x=\"1\"", "x=\"\""}}},
        EditsCase{"NewAttribute", {{"x=\"1\"/>", "x=\"1\" y=\"5\"/>"}}},
        EditsCase{"RemovedAttribute", {{" x=\"1\"", ""}}},
        EditsCase{"RenamedAttribute", {{"x=\"1\"", "width=\"1\""}}},
        EditsCase{"SpacesInTag", {{"id=\"a\" x", "id=\"a\"\n     x"}}, /*changesDocument=*/false},
        EditsCase{"LongerText", {{"some", "some more"}}},
        EditsCase{"RemovedText", {{"some &amp; text", ""}}},
        EditsCase{"ReferenceInText", {{"one", "&lt;1&gt;"}}},
        EditsCase{"SplitText", {{"some", "so<e/>me"}}},
        EditsCase{"RemovedElement", {{"<rect id=\"a\" x=\"1\"/>", ""}}},
        EditsCase{"NewElement", {{"  <circle", "  <rect id=\"n\"/>\n  <circle"}}},
        EditsCase{"NewComment", {{"  <circle", "  <!--n-->\n  <circle"}}},
        EditsCase{"RootAttributeAddedAndRemoved",
                  {{"height=\"80\">", "height=\"80\" viewBox=\"0 0 0 0\">"},
                   {"height=\"80\" viewBox=\"0 0 0 0\">", "height=\"80\">"}}},
        EditsCase{"TextBeforeTheRoot", {{"<!--start-->", "<!--a longer start-->"}}},
        EditsCase{"TextBehindTheRoot", {{"<!--end-->", "<!--a longer end-->"}}},
        EditsCase{"SeveralFromTheFront",
                  {{"x=\"1\"", "x=\"111\""}, {"one", "1"}, {"r=\"3\"", "r=\"33\""}}},
        EditsCase{"SeveralFromTheBack",
                  {{"r=\"3\"", "r=\"33\""}, {"one", "1"}, {"x=\"1\"", "x=\"111\""}}},
        EditsCase{"GroupRemovedThenNextElementEdited",
                  {{"<g id=\"g\"><rect id=\"a\" x=\"1\"/>some &amp; text<rect id=\"b\" "
                    "x=\"2\"/></g>",
                    ""},
                   {"two", "2"},
                   {"r=\"3\"", "r=\"4\""}}}),
    CaseName<testing::TestParamInfo<EditsCase>>);

struct CanvasCase {
  std::string name;
  void (*edit)(SVGDocument& document);

  friend std::ostream& operator<<(std::ostream& os, const CanvasCase& param) {
    return os << param.name;
  }
};

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

class SourceRangesCanvasTest : public testing::TestWithParam<CanvasCase> {};

TEST_P(SourceRangesCanvasTest, FollowEachCanvasEdit) {
  SourceView view = OpenView(kIndentedSource);
  const std::uint64_t revision = view.document().handle()->revision();
  GetParam().edit(view.document());
  EXPECT_THAT(view.sourceText(), Ne(kIndentedSource));
  EXPECT_THAT(DifferencesFromFreshParse(view, revision), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Edits, SourceRangesCanvasTest,
    testing::Values(
        CanvasCase{"SetAttribute",
                   [](SVGDocument& document) {
                     EXPECT_THAT(Find(document, "#a").setAttribute("x", "100"), Succeeds());
                   }},
        CanvasCase{"NewAttribute",
                   [](SVGDocument& document) {
                     EXPECT_THAT(Find(document, "#g").setAttribute("opacity", "0.5"), Succeeds());
                   }},
        CanvasCase{"RemoveAttribute",
                   [](SVGDocument& document) { Find(document, "#a").removeAttribute("x"); }},
        CanvasCase{"RemoveElement", [](SVGDocument& document) { Find(document, "#g").remove(); }},
        CanvasCase{"MoveGroupWithChildrenToTheEnd",
                   [](SVGDocument& document) {
                     EXPECT_THAT(document.svgElement().appendChild(Find(document, "#g")),
                                 Succeeds());
                   }},
        CanvasCase{"MoveElementForward",
                   [](SVGDocument& document) {
                     EXPECT_THAT(document.svgElement().insertBefore(Find(document, "#c"),
                                                                    Find(document, "#g")),
                                 Succeeds());
                   }},
        CanvasCase{"MoveIntoSelfClosingElement",
                   [](SVGDocument& document) {
                     EXPECT_THAT(Find(document, "#c").appendChild(Find(document, "#b")),
                                 Succeeds());
                   }},
        CanvasCase{"SetText",
                   [](SVGDocument& document) {
                     EXPECT_THAT(Find(document, "#t").setTextContent("a < b & c"), Succeeds());
                   }},
        CanvasCase{"SeveralEdits",
                   [](SVGDocument& document) {
                     EXPECT_THAT(Find(document, "#c").setAttribute("r", "30"), Succeeds());
                     Find(document, "#a").remove();
                     EXPECT_THAT(Find(document, "#s").setTextContent("2"), Succeeds());
                     EXPECT_THAT(Find(document, "#b").setAttribute("y", "7"), Succeeds());
                   }}),
    CaseName<testing::TestParamInfo<CanvasCase>>);

TEST(SourceRanges, RemovedElementAndItsChildrenHaveNone) {
  SourceView view = OpenView(kIndentedSource);
  const SVGElement group = Find(view.document(), "#g");
  const SVGElement child = Find(view.document(), "#a");
  Find(view.document(), "#g").remove();

  EXPECT_THAT(view.nodeRange(group), Eq(std::nullopt));
  EXPECT_THAT(view.openingTagRange(group), Eq(std::nullopt));
  EXPECT_THAT(view.closingTagRange(group), Eq(std::nullopt));
  EXPECT_THAT(view.nodeRange(child), Eq(std::nullopt));
  EXPECT_THAT(view.attributeRange(child, "x"), Eq(std::nullopt));
  EXPECT_THAT(view.attributeValueRange(child, "x"), Eq(std::nullopt));
}

TEST(SourceRanges, ElementRemovedInTheSourceHasNone) {
  SourceView view = OpenView(kIndentedSource);
  const SVGElement removed = Find(view.document(), "#a");
  EXPECT_THAT(ApplyToPane(view, {"<rect id=\"a\" x=\"1\"/>", ""}), IsAccepted());
  EXPECT_THAT(view.nodeRange(removed), Eq(std::nullopt));
  EXPECT_THAT(view.attributeRange(removed, "x"), Eq(std::nullopt));
}

/// A range has byte offsets only. The line comes from the source text.
TEST(SourceRanges, TextIsInItsLine) {
  SourceView view = OpenView(InSvg("\n  <q id=\"q\">ab<e/>c</q>\n"));
  const xml::XMLNode q = *xml::XMLNode::TryCast(Find(view.document(), "#q").entityHandle());
  const std::optional<SourceRange> range = view.nodeRange(q.firstChild().value());
  ASSERT_THAT(TextAt(view.sourceText(), range), Eq("ab"));

  const donner::parser::LineOffsets lines(view.sourceText());
  EXPECT_THAT(lines.offsetToLine(*range->start.offset), Eq(2u));
  EXPECT_THAT(lines.offsetToLine(*range->end.offset), Eq(2u));
}

/// Without the view, the place is the one in the text that was opened, which has the old value.
TEST(SourceRanges, ChangedTextHasNoLiteralPlaceAfterTheView) {
  std::optional<SourceView> view = OpenView(InSvg("<text id=\"t\">old</text>"));
  SVGDocument document = view->document();
  xml::XMLNode text =
      Children(xml::XMLNode::TryCast(Find(document, "#t").entityHandle()).value()).front();
  ASSERT_THAT(text.getLiteralValueLocation(), Ne(std::nullopt));

  text.setValue("new");
  EXPECT_THAT(TextAt(view->sourceText(), text.getLiteralValueLocation()), Eq("new"));
  view.reset();

  EXPECT_THAT(text.getLiteralValueLocation(), Eq(std::nullopt));
}

struct DiagnosticCase {
  std::string name;
  TextEdit edit;

  friend std::ostream& operator<<(std::ostream& os, const DiagnosticCase& param) {
    return os << param.name;
  }
};

class SourceDiagnosticPositionTest : public testing::TestWithParam<DiagnosticCase> {};

/// The error of a draft names the same place in the file as the error of reading the whole file.
TEST_P(SourceDiagnosticPositionTest, IsThePlaceInTheFile) {
  SourceView view = OpenView(kIndentedSource);
  EXPECT_THAT(ApplyToPane(view, GetParam().edit), IsSyntaxDraft());
  const std::string pane = view.paneText();
  EXPECT_THAT(pane, Eq(ApplyToText(std::string(kIndentedSource), GetParam().edit)));

  const auto whole = xml::XMLParser::Parse(pane, xml::XMLParser::Options::ParseAll());
  ASSERT_TRUE(whole.hasError());
  const std::optional<ParseDiagnostic> diagnostic = view.latestDiagnostic();
  ASSERT_THAT(diagnostic, Ne(std::nullopt));
  EXPECT_THAT(diagnostic->reason, Eq(whole.error().reason));
  EXPECT_THAT(diagnostic->range.start.offset, Eq(whole.error().range.start.offset));
}

INSTANTIATE_TEST_SUITE_P(
    Errors, SourceDiagnosticPositionTest,
    testing::Values(DiagnosticCase{"AttributeWithoutValue", {"x=\"2\"", "x"}},
                    DiagnosticCase{"AttributeWithoutQuotes", {"r=\"3\"", "r=3"}},
                    DiagnosticCase{"InvalidReferenceInText", {"two", "&#xfffe;"}},
                    DiagnosticCase{"InvalidReferenceInAttribute", {"r=\"3\"", "r=\"&#xfffe;\""}},
                    DiagnosticCase{"InvalidTagName", {"two", "<%/>"}}),
    CaseName<testing::TestParamInfo<DiagnosticCase>>);

/// The parser takes the value of the last one.
TEST(SourceRanges, AttributeThatIsWrittenTwice) {
  SourceView view = OpenView(InSvg("<rect id=\"r\" x=\"1\" x='2'/>"));
  const SVGElement rect = view.document().querySelector("#r").value();
  EXPECT_THAT(rect.getAttribute("x"), Optional(Eq("2")));
  EXPECT_THAT(TextAt(view.sourceText(), view.attributeRange(rect, "x")), Eq("x='2'"));
  EXPECT_THAT(TextAt(view.sourceText(), view.attributeValueRange(rect, "x")), Eq("2"));
}

}  // namespace
}  // namespace donner::svg::source
