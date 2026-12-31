/// @file
/// The exact text that changes through SVG elements and XML nodes write into the source.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <ostream>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/RcString.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;
using testing::Not;
using testing::Optional;

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

xml::XMLNode XmlNode(const SVGElement& element) {
  return xml::XMLNode::TryCast(element.entityHandle()).value();
}

SVGElement NewElement(SVGDocument& document, std::string_view tag) {
  return SVGElement::CreateElement(document, tag).value();
}

/// A change and the content of the root element before and after it.
struct BytesCase {
  std::string name;
  std::string before;
  void (*change)(SVGDocument& document);
  std::string after;

  friend std::ostream& operator<<(std::ostream& os, const BytesCase& param) {
    return os << param.name;
  }
};

std::string CaseName(const testing::TestParamInfo<BytesCase>& info) {
  return info.param.name;
}

class CanvasEditBytesTest : public testing::TestWithParam<BytesCase> {};

TEST_P(CanvasEditBytesTest, AreWritten) {
  SourceView view = OpenView(InSvg(GetParam().before));
  const std::uint64_t revision = view.document().handle()->revision();

  GetParam().change(view.document());

  EXPECT_THAT(view.sourceText(), Eq(InSvg(GetParam().after)));
  EXPECT_THAT(view.paneText(), Eq(view.sourceText()));
  EXPECT_THAT(DifferencesFromFreshParse(view, revision), IsEmpty());
}

void SetFill(SVGDocument& document) {
  EXPECT_THAT(Find(document, "rect").setAttribute("fill", "green"), Succeeds());
}

void RemoveFill(SVGDocument& document) {
  Find(document, "rect").removeAttribute("fill");
}

INSTANTIATE_TEST_SUITE_P(
    Attributes, CanvasEditBytesTest,
    testing::Values(
        BytesCase{"SpaceBeforeSlash", "<rect />", SetFill, "<rect fill=\"green\"/>"},
        BytesCase{"SpaceBeforeTagEnd", "<rect ></rect>", SetFill, "<rect fill=\"green\"></rect>"},
        BytesCase{"BehindAnother", "<rect x='1'/>", SetFill, "<rect x='1' fill=\"green\"/>"},
        BytesCase{"SpacesAroundEqualsStay", "<rect fill = 'red' />", SetFill,
                  "<rect fill = 'green' />"},
        BytesCase{"SingleQuotesAreEscaped", "<rect class='old'/>",
                  [](SVGDocument& document) {
                    EXPECT_THAT(Find(document, "rect").setAttribute("class", "Tom's & \"q\" <r>"),
                                Succeeds());
                  },
                  "<rect class='Tom&apos;s &amp; \"q\" &lt;r&gt;'/>"},
        BytesCase{"RemoveBehindLineBreak", "<rect\n  fill=\"red\" x=\"1\"/>", RemoveFill,
                  "<rect x=\"1\"/>"},
        BytesCase{"RemoveBehindCarriageReturnAndTab", "<rect\r\tfill=\"red\" x=\"1\"/>", RemoveFill,
                  "<rect x=\"1\"/>"}),
    CaseName);

void SetText(SVGDocument& document, std::string_view text) {
  EXPECT_THAT(Find(document, "text").setTextContent(text), Succeeds());
}

INSTANTIATE_TEST_SUITE_P(
    Texts, CanvasEditBytesTest,
    testing::Values(
        BytesCase{"EmptyElement", "<text></text>",
                  [](SVGDocument& document) { SetText(document, "hello"); }, "<text>hello</text>"},
        BytesCase{"SelfClosing", "<text/>",
                  [](SVGDocument& document) { SetText(document, "hello"); }, "<text>hello</text>"},
        BytesCase{"SelfClosingBehindTab", "<text\t/>",
                  [](SVGDocument& document) { SetText(document, "hello"); }, "<text>hello</text>"},
        BytesCase{"SelfClosingBehindLineBreak", "<text\n/>",
                  [](SVGDocument& document) { SetText(document, "hello"); }, "<text>hello</text>"},
        BytesCase{"SelfClosingOnItsOwnLine", "\n  <text/>\n",
                  [](SVGDocument& document) { SetText(document, "hello"); },
                  "\n  <text>hello</text>\n"},
        BytesCase{"IsEscaped", "<text>old</text>",
                  [](SVGDocument& document) { SetText(document, "Tom & <Jerry>"); },
                  "<text>Tom &amp; &lt;Jerry&gt;</text>"},
        BytesCase{"Cleared", "<text>hello</text>",
                  [](SVGDocument& document) { SetText(document, ""); }, "<text></text>"},
        BytesCase{"ReplacesTextAndCData", "<text>one<![CDATA[two]]></text>",
                  [](SVGDocument& document) { SetText(document, "new"); }, "<text>new</text>"},
        BytesCase{"ReplacesCData", "<text><![CDATA[one]]></text>",
                  [](SVGDocument& document) { SetText(document, "new"); }, "<text>new</text>"},
        BytesCase{"ReplacesComments", "<text>one<!-- c -->two</text>",
                  [](SVGDocument& document) { SetText(document, "new"); }, "<text>new</text>"},
        BytesCase{"ReplacesElements", "<text>one<tspan><tspan/></tspan>two</text>",
                  [](SVGDocument& document) { SetText(document, "new"); }, "<text>new</text>"},
        BytesCase{"ClearsInstructionCDataAndElement", "<text><?p d?><![CDATA[one]]><tspan/></text>",
                  [](SVGDocument& document) { SetText(document, ""); }, "<text></text>"},
        BytesCase{"NewTextNodes", "<g/>",
                  [](SVGDocument& document) {
                    xml::XMLDocument tree = document.xmlDocument();
                    xml::XMLNode text = xml::XMLNode::CreateElementNode(tree, "text");
                    text.appendChild(xml::XMLNode::CreateDataNode(tree, "a & "));
                    text.appendChild(xml::XMLNode::CreateDataNode(tree, "b"));
                    XmlNode(Find(document, "g")).appendChild(text);
                  },
                  "<g><text>a &amp; b</text></g>"},
        BytesCase{"RulesAddedToAnInsertedStylesheet", "<g/>",
                  [](SVGDocument& document) {
                    xml::XMLDocument tree = document.xmlDocument();
                    xml::XMLNode style = xml::XMLNode::CreateElementNode(tree, "style");
                    XmlNode(Find(document, "g")).appendChild(style);
                    style.appendChild(xml::XMLNode::CreateDataNode(tree, "g{fill:red}"));
                    style.appendChild(xml::XMLNode::CreateDataNode(tree, "a{fill:lime}"));
                  },
                  "<g><style>g{fill:red}a{fill:lime}</style></g>"}),
    CaseName);

/// Insert a new `<rect>` into \p parent before \p before, or at the end.
void InsertRect(SVGDocument& document, std::string_view parent, std::string_view before = "") {
  const std::optional<SVGElement> reference =
      before.empty() ? std::nullopt : document.querySelector(before);
  const SVGElement rect = NewElement(document, "rect");
  SVGElement target = parent == "svg" ? document.svgElement() : Find(document, parent);
  EXPECT_THAT(reference ? target.insertBefore(rect, *reference) : target.appendChild(rect),
              Succeeds());
}

INSTANTIATE_TEST_SUITE_P(
    Insertions, CanvasEditBytesTest,
    testing::Values(BytesCase{"BeforeOnOneLine", "<circle/>",
                              [](SVGDocument& document) { InsertRect(document, "svg", "circle"); },
                              "<rect/><circle/>"},
                    BytesCase{"IntoEmptyOnOneLine", "<g/>",
                              [](SVGDocument& document) { InsertRect(document, "g"); },
                              "<g><rect/></g>"},
                    BytesCase{"AtTheEndOfLines", "\n  <a/>\n  <g/>\n",
                              [](SVGDocument& document) { InsertRect(document, "svg"); },
                              "\n  <a/>\n  <g/>\n  <rect/>\n"},
                    BytesCase{"BetweenLines", "\n  <a/>\n  <g/>\n",
                              [](SVGDocument& document) { InsertRect(document, "svg", "g"); },
                              "\n  <a/>\n  <rect/>\n  <g/>\n"},
                    BytesCase{"BeforeLines", "\n  <a/>\n  <g/>\n",
                              [](SVGDocument& document) { InsertRect(document, "svg", "a"); },
                              "\n  <rect/>\n  <a/>\n  <g/>\n"},
                    BytesCase{"IntoEmptyOnItsOwnLine", "\n  <g/>\n",
                              [](SVGDocument& document) { InsertRect(document, "g"); },
                              "\n  <g>\n    <rect/>\n  </g>\n"},
                    BytesCase{"IntoEmptyWithLineBreak", "\n  <g>\n  </g>\n",
                              [](SVGDocument& document) { InsertRect(document, "g"); },
                              "\n  <g>\n    <rect/>\n  </g>\n"},
                    BytesCase{"IntoEmptyIndentedWithTab", "\n\t<g/>\n",
                              [](SVGDocument& document) { InsertRect(document, "g"); },
                              "\n\t<g>\n\t\t<rect/>\n\t</g>\n"},
                    BytesCase{"IntoEmptyWithWideIndentation", "\n    <a/>\n    <g/>\n",
                              [](SVGDocument& document) { InsertRect(document, "g"); },
                              "\n    <a/>\n    <g>\n        <rect/>\n    </g>\n"},
                    BytesCase{"IntoEmptyAtTheSecondLevel", "\n   <a>\n      <g></g>\n   </a>\n",
                              [](SVGDocument& document) { InsertRect(document, "g"); },
                              "\n   <a>\n      <g>\n         <rect/>\n      </g>\n   </a>\n"},
                    BytesCase{"IntoEmptyNextToTabs", "\n<a>\n\t<b/>\n</a>\n<g/>\n",
                              [](SVGDocument& document) { InsertRect(document, "g"); },
                              "\n<a>\n\t<b/>\n</a>\n<g>\n\t<rect/>\n</g>\n"},
                    BytesCase{"IntoEmptyInFrontOfWideIndentation", "\n<g/>\n<a>\n    <b/>\n</a>\n",
                              [](SVGDocument& document) { InsertRect(document, "g"); },
                              "\n<g>\n    <rect/>\n</g>\n<a>\n    <b/>\n</a>\n"},
                    BytesCase{"BetweenLinesWithCarriageReturns", "\r\n  <a/>\r\n  <g/>\r\n",
                              [](SVGDocument& document) { InsertRect(document, "svg", "g"); },
                              "\r\n  <a/>\r\n  <rect/>\r\n  <g/>\r\n"},
                    BytesCase{"AtTheEndOfLinesWithCarriageReturns", "\r\n  <a/>\r\n",
                              [](SVGDocument& document) { InsertRect(document, "svg"); },
                              "\r\n  <a/>\r\n  <rect/>\r\n"},
                    BytesCase{"IntoEmptyWithCarriageReturns", "\r\n  <a/>\r\n  <g/>\r\n",
                              [](SVGDocument& document) { InsertRect(document, "g"); },
                              "\r\n  <a/>\r\n  <g>\r\n    <rect/>\r\n  </g>\r\n"},
                    BytesCase{"BetweenLinesWithOnlyCarriageReturns", "\r  <a/>\r  <g/>\r",
                              [](SVGDocument& document) { InsertRect(document, "svg", "g"); },
                              "\r  <a/>\r  <rect/>\r  <g/>\r"},
                    BytesCase{"IntoEmptyWithOnlyCarriageReturns", "\r  <a/>\r  <g/>\r",
                              [](SVGDocument& document) { InsertRect(document, "g"); },
                              "\r  <a/>\r  <g>\r    <rect/>\r  </g>\r"},
                    BytesCase{"IntoEmptyWithoutIndentation", "\n<g/>\n",
                              [](SVGDocument& document) { InsertRect(document, "g"); },
                              "\n<g>\n  <rect/>\n</g>\n"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    Moves, CanvasEditBytesTest,
    testing::Values(
        BytesCase{"ToTheEndOnOneLine", "<g><rect id=\"a\"/><circle id=\"b\"/></g>",
                  [](SVGDocument& document) {
                    EXPECT_THAT(Find(document, "g").appendChild(Find(document, "rect")),
                                Succeeds());
                  },
                  "<g><circle id=\"b\"/><rect id=\"a\"/></g>"},
        BytesCase{"ToTheFrontOnOneLine", "<g><rect id=\"a\"/><circle id=\"b\"/></g>",
                  [](SVGDocument& document) {
                    EXPECT_THAT(Find(document, "g")
                                    .insertBefore(Find(document, "circle"), Find(document, "rect")),
                                Succeeds());
                  },
                  "<g><circle id=\"b\"/><rect id=\"a\"/></g>"},
        BytesCase{"IntoLaterEmptyElement", "<rect id=\"a\"/><g id=\"to\"/>",
                  [](SVGDocument& document) {
                    EXPECT_THAT(Find(document, "g").appendChild(Find(document, "rect")),
                                Succeeds());
                  },
                  "<g id=\"to\"><rect id=\"a\"/></g>"},
        BytesCase{"IntoEarlierEmptyElement", "<g id=\"to\"/><rect id=\"a\"/>",
                  [](SVGDocument& document) {
                    EXPECT_THAT(Find(document, "g").appendChild(Find(document, "rect")),
                                Succeeds());
                  },
                  "<g id=\"to\"><rect id=\"a\"/></g>"},
        BytesCase{"LineToTheEnd", "\n  <a/>\n  <g/>\n  <rect/>\n",
                  [](SVGDocument& document) {
                    EXPECT_THAT(document.svgElement().appendChild(Find(document, "a")), Succeeds());
                  },
                  "\n  <g/>\n  <rect/>\n  <a/>\n"},
        BytesCase{"LineToTheFront", "\n  <a/>\n  <g/>\n  <rect/>\n",
                  [](SVGDocument& document) {
                    EXPECT_THAT(document.svgElement().insertBefore(Find(document, "rect"),
                                                                   Find(document, "a")),
                                Succeeds());
                  },
                  "\n  <rect/>\n  <a/>\n  <g/>\n"},
        BytesCase{"TextNode", "<a>text</a><g></g>",
                  [](SVGDocument& document) {
                    XmlNode(Find(document, "g"))
                        .appendChild(XmlNode(Find(document, "a")).firstChild().value());
                  },
                  "<a></a><g>text</g>"},
        BytesCase{"NewGroupWithCommentsAndInstruction", "<a/><g/>",
                  [](SVGDocument& document) {
                    xml::XMLDocument tree = document.xmlDocument();
                    xml::XMLNode node = xml::XMLNode::CreateElementNode(tree, "g");
                    node.appendChild(xml::XMLNode::CreateCommentNode(tree, "before"));
                    node.appendChild(
                        xml::XMLNode::CreateProcessingInstructionNode(tree, "target", "data"));
                    node.appendChild(xml::XMLNode::CreateElementNode(tree, "rect"));
                    node.appendChild(xml::XMLNode::CreateCommentNode(tree, "after"));
                    XmlNode(Find(document, "a")).appendChild(node);
                    EXPECT_THAT(Find(document, "svg > g").appendChild(Find(document, "a > g")),
                                Succeeds());
                  },
                  "<a></a><g><g><!--before--><?target data?><rect/><!--after--></g></g>"}),
    CaseName);

void RemoveById(SVGDocument& document) {
  Find(document, "#a").remove();
}

/// An element on its own line goes with its line, whatever the line end is. On a shared line only
/// the element goes.
INSTANTIATE_TEST_SUITE_P(
    Removals, CanvasEditBytesTest,
    testing::Values(
        BytesCase{"Line", "\n  <g id=\"a\"/>\n  <rect/>\n", RemoveById, "\n  <rect/>\n"},
        BytesCase{"LastLine", "\n  <rect/>\n  <g id=\"a\"/>\n", RemoveById, "\n  <rect/>\n"},
        BytesCase{"LineWithCarriageReturns", "\r\n  <g id=\"a\"/>\r\n  <rect/>\r\n", RemoveById,
                  "\r\n  <rect/>\r\n"},
        BytesCase{"LineWithOnlyCarriageReturns", "\r  <g id=\"a\"/>\r  <rect/>\r", RemoveById,
                  "\r  <rect/>\r"},
        BytesCase{"LinesOfAGroup", "\n  <g id=\"a\">\n    <circle/>\n  </g>\n  <rect/>\n",
                  RemoveById, "\n  <rect/>\n"},
        BytesCase{"BehindText", "prefix<g id=\"a\"/>", RemoveById, "prefix"},
        BytesCase{"BeforeSpaceOnTheSameLine", "<g id=\"a\"/> <rect/>", RemoveById, " <rect/>"}),
    CaseName);

/// Insertion and removal give the text from before.
class InsertAndRemoveTest : public testing::TestWithParam<BytesCase> {};

TEST_P(InsertAndRemoveTest, RestoresTheText) {
  SourceView view = OpenView(InSvg(GetParam().before));
  const ViewState before = StateOf(view);
  GetParam().change(view.document());
  EXPECT_THAT(view.sourceText(), Not(Eq(before.sourceText)));

  Find(view.document(), "rect").remove();

  EXPECT_THAT(view.sourceText(), Eq(before.sourceText));
  EXPECT_THAT(DescribeRanges(view), Eq(before.ranges));
  EXPECT_THAT(DifferencesFromFreshParse(view, before.revision), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Places, InsertAndRemoveTest,
    testing::Values(BytesCase{"Before", "\n  <a/>\n  <g></g>\n",
                              [](SVGDocument& document) { InsertRect(document, "svg", "a"); }, ""},
                    BytesCase{"Between", "\n  <a/>\n  <g></g>\n",
                              [](SVGDocument& document) { InsertRect(document, "svg", "g"); }, ""},
                    BytesCase{"AtTheEnd", "\n  <a/>\n  <g></g>\n",
                              [](SVGDocument& document) { InsertRect(document, "svg"); }, ""},
                    BytesCase{"OnOneLine", "<a/><g></g>",
                              [](SVGDocument& document) { InsertRect(document, "svg", "g"); }, ""},
                    BytesCase{"InsideLinesOfText", "\n  <text>\n    ab\n  </text>\n",
                              [](SVGDocument& document) { InsertRect(document, "text"); }, ""}),
    CaseName);

/// An insertion into lines of text goes behind all of the text, and can be edited.
TEST(CanvasEditBytes, InsertionIntoLinesOfTextCanBeEdited) {
  SourceView view = OpenView(InSvg("\n  <text>\n    ab\n  </text>\n"));
  SVGElement span = NewElement(view.document(), "tspan");
  EXPECT_THAT(span.setAttribute("x", "1"), Succeeds());
  EXPECT_THAT(Find(view.document(), "text").appendChild(span), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(InSvg("\n  <text>\n    ab\n  <tspan x=\"1\"/></text>\n")));
  EXPECT_THAT(ApplyToPane(view, {"x=\"1\"", "x=\"2\""}), IsAccepted());
  EXPECT_THAT(span.getAttribute("x"), Optional(Eq("2")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// The new value can be a part of the text that the change replaces.
TEST(CanvasEditBytes, ValueCanBeAPartOfTheSource) {
  SourceView view = OpenView(InSvg("<g><title>first words</title></g><text>old</text>"));
  const auto words = [&view] {
    const std::string_view source = view.sourceText();
    return source.substr(source.find("first words"), 11);
  };

  EXPECT_THAT(Find(view.document(), "text").setTextContent(words()), Succeeds());
  EXPECT_THAT(Find(view.document(), "g").setAttribute("class", words()), Succeeds());
  EXPECT_THAT(Find(view.document(), "title").setTextContent(words().substr(6)), Succeeds());

  EXPECT_THAT(
      view.sourceText(),
      Eq(InSvg("<g class=\"first words\"><title>words</title></g><text>first words</text>")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// Only elements have attributes. The text stays as it is.
TEST(CanvasEditBytes, TextNodeGetsNoAttribute) {
  SourceView view = OpenView(InSvg("<text>hello</text>"));
  XmlNode(Find(view.document(), "text")).firstChild()->setAttribute("fill", "blue");
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<text>hello</text>")));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
}

/// A change of a node that is not in the root element, and the whole source before and after it.
struct OutsideCase {
  std::string name;
  std::string before;
  void (*change)(xml::XMLDocument& tree);
  std::string after;

  friend std::ostream& operator<<(std::ostream& os, const OutsideCase& param) {
    return os << param.name;
  }
};

class ChangeOutsideTheRootTest : public testing::TestWithParam<OutsideCase> {};

/// The XML declaration, comments, and instructions around the root element are nodes as well.
TEST_P(ChangeOutsideTheRootTest, IsWritten) {
  SourceView view = OpenView(GetParam().before);
  xml::XMLDocument tree = view.document().xmlDocument();

  GetParam().change(tree);

  EXPECT_THAT(view.sourceText(), Eq(GetParam().after));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Nodes, ChangeOutsideTheRootTest,
    testing::Values(
        OutsideCase{"ChangedAttributeOfDeclaration", "<?xml version=\"1.0\"?>" + InSvg(""),
                    [](xml::XMLDocument& tree) {
                      tree.root().firstChild()->setAttribute("version", "1.1");
                    },
                    "<?xml version=\"1.1\"?>" + InSvg("")},
        OutsideCase{"NewAttributeOfDeclaration", "<?xml version=\"1.0\"?>" + InSvg(""),
                    [](xml::XMLDocument& tree) {
                      xml::XMLNode declaration = tree.root().firstChild().value();
                      declaration.setAttribute("encoding", "UTF-8");
                      declaration.setAttribute("encoding", "utf-8");
                    },
                    "<?xml version=\"1.0\" encoding=\"utf-8\"?>" + InSvg("")},
        OutsideCase{
            "RemovedAttributeOfDeclaration",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>" + InSvg(""),
            [](xml::XMLDocument& tree) { tree.root().firstChild()->removeAttribute("encoding"); },
            "<?xml version=\"1.0\"?>" + InSvg("")},
        OutsideCase{"CommentInFront", "<!--a-->" + InSvg(""),
                    [](xml::XMLDocument& tree) { tree.root().firstChild()->setValue("b"); },
                    "<!--b-->" + InSvg("")},
        OutsideCase{"InstructionBehind", InSvg("") + "<?p a?>",
                    [](xml::XMLDocument& tree) { tree.root().lastChild()->setValue("b"); },
                    InSvg("") + "<?p b?>"},
        OutsideCase{"RemovedComment", InSvg("") + "<!--a-->",
                    [](xml::XMLDocument& tree) { tree.root().lastChild()->remove(); }, InSvg("")},
        OutsideCase{"NewComment", InSvg(""),
                    [](xml::XMLDocument& tree) {
                      tree.root().appendChild(xml::XMLNode::CreateCommentNode(tree, "a"));
                    },
                    InSvg("") + "<!--a-->"}),
    [](const testing::TestParamInfo<OutsideCase>& info) { return info.param.name; });

/// A change is refused if XML cannot hold the value, or the element cannot have text.
struct RefusedCase {
  std::string name;
  Expected<void, DomError> (*change)(SVGDocument& document);

  friend std::ostream& operator<<(std::ostream& os, const RefusedCase& param) {
    return os << param.name;
  }
};

class RefusedChangeTest : public testing::TestWithParam<RefusedCase> {};

TEST_P(RefusedChangeTest, IsRefused) {
  SourceView view = OpenView(InSvg("<rect class=\"old\"/><text>hello<tspan/></text><g/>"));
  const ViewState before = StateOf(view);

  EXPECT_THAT(GetParam().change(view.document()), Not(Succeeds()));

  EXPECT_THAT(view.sourceText(), Eq(before.sourceText));
  EXPECT_THAT(DescribeRanges(view), Eq(before.ranges));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Changes, RefusedChangeTest,
    testing::Values(RefusedCase{"Attribute",
                                [](SVGDocument& document) {
                                  return Find(document, "rect").setAttribute("class", "bad\x01");
                                }},
                    RefusedCase{"NewAttribute",
                                [](SVGDocument& document) {
                                  return Find(document, "g").setAttribute("class", "bad\x01");
                                }},
                    RefusedCase{"AttributeName",
                                [](SVGDocument& document) {
                                  return Find(document, "g").setAttribute("\x80name", "blue");
                                }},
                    RefusedCase{"Text",
                                [](SVGDocument& document) {
                                  return Find(document, "text").setTextContent("bad\x01");
                                }},
                    RefusedCase{
                        "AppendedText",
                        [](SVGDocument& document) {
                          return Find(document, "text").cast<SVGTextElement>().appendText("a\vb");
                        }},
                    RefusedCase{"InsertedText",
                                [](SVGDocument& document) {
                                  SVGElement text = NewElement(document, "text");
                                  const Expected<void, DomError> set = text.setTextContent("\x01");
                                  return set ? Find(document, "g").appendChild(text) : set;
                                }},
                    RefusedCase{"TextOfGroup",
                                [](SVGDocument& document) {
                                  return Find(document, "g").setTextContent("text");
                                }}),
    [](const testing::TestParamInfo<RefusedCase>& info) { return info.param.name; });

struct RootNamespaceCase {
  std::string name;
  std::string source;
  xml::XMLQualifiedNameRef declaration;

  friend std::ostream& operator<<(std::ostream& os, const RootNamespaceCase& param) {
    return os << param.name;
  }
};

/// Without the SVG namespace on the root element, the source cannot be opened again.
class RootNamespaceTest : public testing::TestWithParam<RootNamespaceCase> {};

TEST_P(RootNamespaceTest, StaysDeclared) {
  SourceView view = OpenView(GetParam().source);
  SVGElement root = view.document().svgElement();
  const ViewState before = StateOf(view);

  EXPECT_THAT(root.setAttribute(GetParam().declaration, "http://example.invalid/other"),
              IsDomError(DomErrorType::OperationError));
  EXPECT_THAT(root.setAttribute(GetParam().declaration, ""),
              IsDomError(DomErrorType::OperationError));
  root.removeAttribute(GetParam().declaration);

  EXPECT_THAT(StateOf(view), Eq(before));
  EXPECT_THAT(root.setAttribute(GetParam().declaration, "http://www.w3.org/2000/svg"), Succeeds());
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

TEST_P(RootNamespaceTest, OtherDeclarationsCanChange) {
  SourceView view = OpenView(GetParam().source);
  SVGElement root = view.document().svgElement();
  const xml::XMLQualifiedNameRef other("xmlns", "other");
  EXPECT_THAT(root.setAttribute(other, "http://example.invalid/other"), Succeeds());
  EXPECT_THAT(root.setAttribute(other, "http://example.invalid/changed"), Succeeds());
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
  root.removeAttribute(other);
  EXPECT_THAT(view.sourceText(), Eq(GetParam().source));
}

INSTANTIATE_TEST_SUITE_P(
    Declarations, RootNamespaceTest,
    testing::Values(RootNamespaceCase{"Default", InSvg("<g/>"), "xmlns"},
                    RootNamespaceCase{
                        "Prefix", "<s:svg xmlns:s=\"http://www.w3.org/2000/svg\"><s:g/></s:svg>",
                        xml::XMLQualifiedNameRef("xmlns", "s")}),
    [](const testing::TestParamInfo<RootNamespaceCase>& info) { return info.param.name; });

/// A change of the text in front of the root element.
struct PrologStep {
  std::string name;
  TextEdit change;  ///< Change of the bytes.
  /// Makes the change on the canvas, or null to type it.
  void (*applyToCanvas)(xml::XMLDocument& tree) = nullptr;

  friend std::ostream& operator<<(std::ostream& os, const PrologStep& param) {
    return os << param.name;
  }
};

xml::XMLNode ChildOfType(xml::XMLDocument& tree, xml::XMLNode::Type type) {
  std::optional<xml::XMLNode> child = tree.root().firstChild();
  while (child->type() != type) {
    child = child->nextSibling();
  }
  return *child;
}

using DoctypeParam = std::tuple<PrologStep, PrologStep>;

/// The parameters are an edit in front of the DOCTYPE, and a change of the DOCTYPE after it.
class DoctypeBehindAnEditTest : public testing::TestWithParam<DoctypeParam> {
protected:
  static void Apply(SourceView& view, const PrologStep& step) {
    if (step.applyToCanvas == nullptr) {
      EXPECT_THAT(ApplyToPane(view, step.change), IsAccepted());
      return;
    }
    xml::XMLDocument tree = view.document().xmlDocument();
    step.applyToCanvas(tree);
  }
};

TEST_P(DoctypeBehindAnEditTest, IsChangedAndRestoredExactly) {
  const auto& [front, change] = GetParam();
  const std::string source =
      "<?xml version=\"1.0\"?><!--note--><!DOCTYPE svg [<!ENTITY e \"v\">]>" + InSvg("<g/>");
  const std::string edited = ApplyToText(source, front.change);
  SourceView view = OpenView(source);
  Apply(view, front);
  EXPECT_THAT(view.sourceText(), Eq(edited));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
  (void)view.takePendingByteDeltas();

  Apply(view, change);
  EXPECT_THAT(view.sourceText(), Eq(ApplyToText(edited, change.change)));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());

  const std::vector<SourceByteDelta> deltas = view.takePendingByteDeltas();
  for (const SourceByteDelta& delta : std::views::reverse(deltas)) {
    EXPECT_THAT(view.applyEdit(SourceEdit{.start = delta.start,
                                          .end = delta.start + delta.newText.size(),
                                          .replacement = delta.oldText}),
                IsAccepted());
  }
  EXPECT_THAT(view.sourceText(), Eq(edited));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
  EXPECT_THAT(DifferencesInNodes(view), IsEmpty());
}

constexpr std::string_view kDoctype = "<!DOCTYPE svg [<!ENTITY e \"v\">]>";

INSTANTIATE_TEST_SUITE_P(
    Edits, DoctypeBehindAnEditTest,
    testing::Combine(
        testing::Values(
            PrologStep{"NoEdit", {"<!--note-->", "<!--note-->"}},
            PrologStep{"TypedComment", {"<!--note-->", "<!--a longer note-->"}},
            PrologStep{"LongerComment",
                       {"<!--note-->", "<!--a longer note-->"},
                       [](xml::XMLDocument& tree) {
                         ChildOfType(tree, xml::XMLNode::Type::Comment).setValue("a longer note");
                       }},
            PrologStep{"ShorterComment",
                       {"<!--note-->", "<!--n-->"},
                       [](xml::XMLDocument& tree) {
                         ChildOfType(tree, xml::XMLNode::Type::Comment).setValue("n");
                       }},
            PrologStep{"RemovedComment",
                       {"<!--note-->", ""},
                       [](xml::XMLDocument& tree) {
                         ChildOfType(tree, xml::XMLNode::Type::Comment).remove();
                       }},
            PrologStep{"NewComment",
                       {"<!--note-->", "<!--new--><!--note-->"},
                       [](xml::XMLDocument& tree) {
                         tree.root().insertBefore(xml::XMLNode::CreateCommentNode(tree, "new"),
                                                  ChildOfType(tree, xml::XMLNode::Type::Comment));
                       }},
            PrologStep{"NewAttributeOfDeclaration",
                       {"\"1.0\"", "\"1.0\" encoding=\"UTF-8\""},
                       [](xml::XMLDocument& tree) {
                         tree.root().firstChild()->setAttribute("encoding", "UTF-8");
                       }}),
        testing::Values(PrologStep{"RemovedOnCanvas",
                                   {std::string(kDoctype), ""},
                                   [](xml::XMLDocument& tree) {
                                     ChildOfType(tree, xml::XMLNode::Type::DocType).remove();
                                   }},
                        PrologStep{"RemovedInText", {std::string(kDoctype), ""}},
                        PrologStep{"ChangedInText", {"e \"v\"", "e \"value\""}})),
    [](const testing::TestParamInfo<DoctypeParam>& info) {
      return std::get<0>(info.param).name + "_" + std::get<1>(info.param).name;
    });

class ContentBehindARemovedDoctypeTest : public testing::TestWithParam<std::string> {};

/// The parameter is the comment in front of the DOCTYPE when it is removed.
TEST_P(ContentBehindARemovedDoctypeTest, CanBeEdited) {
  SourceView view = OpenView("<!--note-->" + std::string(kDoctype) + InSvg("<g/><rect/>"));
  xml::XMLDocument tree = view.document().xmlDocument();
  ChildOfType(tree, xml::XMLNode::Type::Comment).setValue(RcString(GetParam()));
  ChildOfType(tree, xml::XMLNode::Type::DocType).remove();
  EXPECT_THAT(view.sourceText(), Eq("<!--" + GetParam() + "-->" + InSvg("<g/><rect/>")));

  EXPECT_THAT(ApplyToPane(view, {"<g/>", "<g id=\"g\"/>"}), IsAccepted());
  EXPECT_THAT(ApplyToPane(view, {"<svg ", "<svg id=\"s\" "}), IsAccepted());
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Comments, ContentBehindARemovedDoctypeTest,
                         testing::Values("note", "n", "a longer note"),
                         [](const testing::TestParamInfo<std::string>& info) {
                           return "Size" + std::to_string(info.param.size());
                         });

/// The first comment in \p parent with the text \p value.
xml::XMLNode CommentIn(const xml::XMLNode& parent, std::string_view value) {
  std::optional<xml::XMLNode> child = parent.firstChild();
  while (child->type() != xml::XMLNode::Type::Comment || child->value() != RcString(value)) {
    child = child->nextSibling();
  }
  return *child;
}

struct OutsideMoveCase {
  std::string name;
  /// Move a comment in \p tree, whose root element is \p svg.
  Expected<void, DomError> (*move)(xml::XMLNode tree, xml::XMLNode svg);
  std::string expected;

  friend std::ostream& operator<<(std::ostream& os, const OutsideMoveCase& param) {
    return os << param.name;
  }
};

/// Moves of comments in front of the root element, in it and behind it.
class OutsideMoveTest : public testing::TestWithParam<OutsideMoveCase> {};

TEST_P(OutsideMoveTest, MovesTheBytes) {
  SourceView view = OpenView("<!--a--><!--bb-->" + InSvg("<g/><!--c-->") + "<!--d--><!--ee-->");
  xml::XMLDocument tree = view.document().xmlDocument();
  EXPECT_THAT(GetParam().move(tree.root(), ChildOfType(tree, xml::XMLNode::Type::Element)),
              Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(GetParam().expected));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Moves, OutsideMoveTest,
    testing::Values(
        OutsideMoveCase{"FrontToTheRootElement",
                        [](xml::XMLNode tree, xml::XMLNode svg) {
                          return tree.insertBefore(CommentIn(tree, "a"), svg);
                        },
                        "<!--bb--><!--a-->" + InSvg("<g/><!--c-->") + "<!--d--><!--ee-->"},
        OutsideMoveCase{"FrontToTheStart",
                        [](xml::XMLNode tree, xml::XMLNode) {
                          return tree.insertBefore(CommentIn(tree, "bb"), CommentIn(tree, "a"));
                        },
                        "<!--bb--><!--a-->" + InSvg("<g/><!--c-->") + "<!--d--><!--ee-->"},
        OutsideMoveCase{
            "FrontToTheEnd",
            [](xml::XMLNode tree, xml::XMLNode) { return tree.appendChild(CommentIn(tree, "a")); },
            "<!--bb-->" + InSvg("<g/><!--c-->") + "<!--d--><!--ee--><!--a-->"},
        OutsideMoveCase{"FrontBetweenTheEnds",
                        [](xml::XMLNode tree, xml::XMLNode) {
                          return tree.insertBefore(CommentIn(tree, "a"), CommentIn(tree, "ee"));
                        },
                        "<!--bb-->" + InSvg("<g/><!--c-->") + "<!--d--><!--a--><!--ee-->"},
        OutsideMoveCase{"FrontIntoTheRoot",
                        [](xml::XMLNode tree, xml::XMLNode svg) {
                          return svg.insertBefore(CommentIn(tree, "a"), CommentIn(svg, "c"));
                        },
                        "<!--bb-->" + InSvg("<g/><!--a--><!--c-->") + "<!--d--><!--ee-->"},
        OutsideMoveCase{"RootToTheFront",
                        [](xml::XMLNode tree, xml::XMLNode svg) {
                          return tree.insertBefore(CommentIn(svg, "c"), svg);
                        },
                        "<!--a--><!--bb--><!--c-->" + InSvg("<g/>") + "<!--d--><!--ee-->"},
        OutsideMoveCase{"RootBehindTheRoot",
                        [](xml::XMLNode tree, xml::XMLNode svg) {
                          return tree.insertBefore(CommentIn(svg, "c"), CommentIn(tree, "ee"));
                        },
                        "<!--a--><!--bb-->" + InSvg("<g/>") + "<!--d--><!--c--><!--ee-->"},
        OutsideMoveCase{"EndToTheFront",
                        [](xml::XMLNode tree, xml::XMLNode) {
                          return tree.insertBefore(CommentIn(tree, "ee"), CommentIn(tree, "a"));
                        },
                        "<!--ee--><!--a--><!--bb-->" + InSvg("<g/><!--c-->") + "<!--d-->"},
        OutsideMoveCase{"LastToTheFirstAtTheEnd",
                        [](xml::XMLNode tree, xml::XMLNode) {
                          return tree.insertBefore(CommentIn(tree, "ee"), CommentIn(tree, "d"));
                        },
                        "<!--a--><!--bb-->" + InSvg("<g/><!--c-->") + "<!--ee--><!--d-->"},
        OutsideMoveCase{"EndIntoTheRoot",
                        [](xml::XMLNode tree, xml::XMLNode svg) {
                          return svg.appendChild(CommentIn(tree, "d"));
                        },
                        "<!--a--><!--bb-->" + InSvg("<g/><!--c--><!--d-->") + "<!--ee-->"}),
    [](const testing::TestParamInfo<OutsideMoveCase>& info) { return info.param.name; });

constexpr std::string_view kXmlDeclaration = "<?xml version=\"1.0\"?>";

/// An insertion of a new node next to the root element.
struct OutsideInsertCase {
  std::string name;
  std::string source;
  xml::XMLNode (*create)(xml::XMLDocument& tree);
  /// Type of the sibling behind the new node, or `std::nullopt` to append it.
  std::optional<xml::XMLNode::Type> reference;
  std::string expected = {};  ///< Text afterwards, if the insertion works.

  friend std::ostream& operator<<(std::ostream& os, const OutsideInsertCase& param) {
    return os << param.name;
  }
};

/// The new node of \p param, which is not in the document yet.
xml::XMLNode NewOutsideNode(SourceView& view, const OutsideInsertCase& param) {
  xml::XMLDocument tree = view.document().xmlDocument();
  return param.create(tree);
}

Expected<void, DomError> InsertNextToTheRoot(SourceView& view, const xml::XMLNode& node,
                                             const OutsideInsertCase& param) {
  xml::XMLDocument tree = view.document().xmlDocument();
  return param.reference.has_value()
             ? tree.root().insertBefore(node, ChildOfType(tree, *param.reference))
             : tree.root().appendChild(node);
}

xml::XMLNode NewComment(xml::XMLDocument& tree) {
  return xml::XMLNode::CreateCommentNode(tree, "new");
}

xml::XMLNode NewDoctype(xml::XMLDocument& tree) {
  return xml::XMLNode::CreateDocTypeNode(tree, "svg [<!ENTITY e \"v\">]");
}

xml::XMLNode NewXmlDeclaration(xml::XMLDocument& tree) {
  xml::XMLNode declaration = xml::XMLNode::CreateXMLDeclarationNode(tree);
  declaration.setAttribute("version", "1.0");
  return declaration;
}

class OutsideInsertTest : public testing::TestWithParam<OutsideInsertCase> {};

/// The new text also opens, and the content behind the node can be edited.
TEST_P(OutsideInsertTest, WritesTheNode) {
  SourceView view = OpenView(GetParam().source);
  const xml::XMLNode node = NewOutsideNode(view, GetParam());
  EXPECT_THAT(InsertNextToTheRoot(view, node, GetParam()), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(GetParam().expected));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());

  EXPECT_THAT(ApplyToPane(view, {"<g/>", "<g class=\"c\"/>"}), IsAccepted());
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Places, OutsideInsertTest,
    testing::Values(OutsideInsertCase{"CommentBehindTheXmlDeclaration",
                                      std::string(kXmlDeclaration) + InSvg("<g/>"), NewComment,
                                      xml::XMLNode::Type::Element,
                                      std::string(kXmlDeclaration) + "<!--new-->" + InSvg("<g/>")},
                    OutsideInsertCase{"XmlDeclarationInFront", "<!--a-->" + InSvg("<g/>"),
                                      NewXmlDeclaration, xml::XMLNode::Type::Comment,
                                      std::string(kXmlDeclaration) + "<!--a-->" + InSvg("<g/>")},
                    OutsideInsertCase{
                        "DoctypeInFrontOfTheRoot", "<!--a-->" + InSvg("<g/>"), NewDoctype,
                        xml::XMLNode::Type::Element,
                        "<!--a--><!DOCTYPE svg [<!ENTITY e \"v\">]>" + InSvg("<g/>")}),
    [](const testing::TestParamInfo<OutsideInsertCase>& info) { return info.param.name; });

TEST(OutsideInsert, NewDoctypeDeclaresItsEntities) {
  SourceView view = OpenView(InSvg("<g/>"));
  xml::XMLDocument tree = view.document().xmlDocument();
  EXPECT_THAT(
      tree.root().insertBefore(NewDoctype(tree), ChildOfType(tree, xml::XMLNode::Type::Element)),
      Succeeds());
  EXPECT_THAT(ApplyToPane(view, {"<g/>", "<g class=\"&e;\"/>"}), IsAccepted());
  EXPECT_THAT(Find(view.document(), "g").getAttribute("class"), Optional(Eq("v")));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
}

class RefusedOutsideInsertTest : public testing::TestWithParam<OutsideInsertCase> {};

/// A file with the node at this place would not open, or its content would change.
TEST_P(RefusedOutsideInsertTest, ChangesNothing) {
  SourceView view = OpenView(GetParam().source);
  const xml::XMLNode node = NewOutsideNode(view, GetParam());
  const ViewState before = StateOf(view);
  EXPECT_THAT(InsertNextToTheRoot(view, node, GetParam()),
              IsDomError(DomErrorType::OperationError));
  EXPECT_THAT(StateOf(view), Eq(before));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Places, RefusedOutsideInsertTest,
    testing::Values(
        OutsideInsertCase{"CommentInFrontOfTheXmlDeclaration",
                          std::string(kXmlDeclaration) + InSvg("<g/>"), NewComment,
                          xml::XMLNode::Type::XMLDeclaration},
        OutsideInsertCase{"SecondXmlDeclaration", std::string(kXmlDeclaration) + InSvg("<g/>"),
                          NewXmlDeclaration, xml::XMLNode::Type::XMLDeclaration},
        OutsideInsertCase{"XmlDeclarationBehindAComment", "<!--a-->" + InSvg("<g/>"),
                          NewXmlDeclaration, xml::XMLNode::Type::Element},
        OutsideInsertCase{"XmlDeclarationBehindASpace", "\n" + InSvg("<g/>"), NewXmlDeclaration,
                          xml::XMLNode::Type::Element},
        OutsideInsertCase{"XmlDeclarationAtTheEnd", InSvg("<g/>"), NewXmlDeclaration, std::nullopt},
        OutsideInsertCase{"SecondDoctype", std::string(kDoctype) + InSvg("<g/>"), NewDoctype,
                          xml::XMLNode::Type::Element},
        OutsideInsertCase{"DoctypeBehindTheRoot", InSvg("<g/>"), NewDoctype, std::nullopt},
        OutsideInsertCase{
            "DoctypeThatDoesNotEnd", InSvg("<g/>"),
            [](xml::XMLDocument& tree) { return xml::XMLNode::CreateDocTypeNode(tree, "svg ["); },
            xml::XMLNode::Type::Element},
        OutsideInsertCase{"DoctypeInFrontOfAReference", InSvg("<g class=\"&e;\"/>"), NewDoctype,
                          xml::XMLNode::Type::Element},
        OutsideInsertCase{
            "Text", InSvg("<g/>"),
            [](xml::XMLDocument& tree) { return xml::XMLNode::CreateDataNode(tree, "text"); },
            xml::XMLNode::Type::Element},
        OutsideInsertCase{
            "CDataAtTheEnd", InSvg("<g/>"),
            [](xml::XMLDocument& tree) { return xml::XMLNode::CreateCDataNode(tree, "text"); },
            std::nullopt}),
    [](const testing::TestParamInfo<OutsideInsertCase>& info) { return info.param.name; });

/// A document that had a view before gets a new one. It has nodes of all types next to its root.
class OutsideOfAnAttachedRootTest : public testing::Test {
protected:
  static SVGDocument OpenWithoutView() {
    SourceView view =
        OpenView(std::string(kXmlDeclaration) + "<!--a--><?foo a?>" + std::string(kDoctype) +
                 std::string(kStylesheet) + InSvg("<g/>") + "<!--b--><?foo b?>");
    return view.document();
  }

  static constexpr std::string_view kStylesheet =
      "<?xml-stylesheet type=\"text/css\" href=\"a.css\"?>";

  SVGDocument document_ = OpenWithoutView();
  Expected<SourceView, DomError> view_ = SourceView::Attach(document_);
  xml::XMLDocument tree_ = document_.xmlDocument();
};

/// The entities are replaced by their text, so the declarations are not needed.
TEST_F(OutsideOfAnAttachedRootTest, HasCommentsAndInstructionsInItsText) {
  ASSERT_THAT(view_, Succeeds());
  EXPECT_THAT(view_->sourceText(), Eq("<!--a--><?foo a?>" + std::string(kStylesheet) +
                                      InSvg("<g/>") + "<!--b--><?foo b?>"));
}

TEST_F(OutsideOfAnAttachedRootTest, RemovesTheTextOfTheRemovedNode) {
  ASSERT_THAT(view_, Succeeds());
  ChildOfType(tree_, xml::XMLNode::Type::ProcessingInstruction).remove();
  EXPECT_THAT(view_->sourceText(),
              Eq("<!--a-->" + std::string(kStylesheet) + InSvg("<g/>") + "<!--b--><?foo b?>"));
  ChildOfType(tree_, xml::XMLNode::Type::Comment).remove();
  EXPECT_THAT(view_->sourceText(),
              Eq(std::string(kStylesheet) + InSvg("<g/>") + "<!--b--><?foo b?>"));
  EXPECT_THAT(ApplyToPane(*view_, {"<g/>", "<g class=\"c\"/>"}), IsAccepted());
}

TEST_F(OutsideOfAnAttachedRootTest, GetsANewNodeInFrontOfAnother) {
  ASSERT_THAT(view_, Succeeds());
  EXPECT_THAT(tree_.root().insertBefore(
                  NewComment(tree_), ChildOfType(tree_, xml::XMLNode::Type::ProcessingInstruction)),
              Succeeds());
  EXPECT_THAT(view_->sourceText(), Eq("<!--a--><!--new--><?foo a?>" + std::string(kStylesheet) +
                                      InSvg("<g/>") + "<!--b--><?foo b?>"));
}

/// The declaration is in the tree only, so there is no place in the text in front of it.
TEST_F(OutsideOfAnAttachedRootTest, RefusesANewNodeInFrontOfADeclaration) {
  ASSERT_THAT(view_, Succeeds());
  const ViewState before = StateOf(*view_);
  EXPECT_THAT(
      tree_.root().insertBefore(NewComment(tree_), ChildOfType(tree_, xml::XMLNode::Type::DocType)),
      IsDomError(DomErrorType::OperationError));
  EXPECT_THAT(StateOf(*view_), Eq(before));
}

/// The file has comments and an instruction that are not well-formed, but it can be opened.
TEST(OutsideOfAnAttachedRoot, KeepsNodesThatTheParserAccepts) {
  const std::string source =
      "<!-- made by a -- b --><?a:b c?>" + InSvg("<g/>") + "<!--- title ---><!--last-->";
  std::optional<SourceView> opened = OpenView(source);
  SVGDocument document = opened->document();
  opened.reset();

  const Expected<SourceView, DomError> view = SourceView::Attach(document);

  ASSERT_THAT(view, Succeeds());
  EXPECT_THAT(view->sourceText(), Eq(source));
  xml::XMLDocument tree = document.xmlDocument();
  CommentIn(tree.root(), "last").remove();
  ChildOfType(tree, xml::XMLNode::Type::ProcessingInstruction).remove();
  EXPECT_THAT(view->sourceText(),
              Eq("<!-- made by a -- b -->" + InSvg("<g/>") + "<!--- title --->"));
}

/// The root element of a document made by code is not a child of the document node before.
class OutsideOfACreatedRootTest : public testing::Test {
protected:
  static SVGDocument Create() {
    SVGDocument document;
    EXPECT_THAT(document.svgElement().appendChild(NewElement(document, "g")), Succeeds());
    xml::XMLDocument tree = document.xmlDocument();
    EXPECT_THAT(tree.root().appendChild(NewComment(tree)), Succeeds());
    return document;
  }

  SVGDocument document_ = Create();
  Expected<SourceView, DomError> view_ = SourceView::Attach(document_);
};

TEST_F(OutsideOfACreatedRootTest, IsWritten) {
  ASSERT_THAT(view_, Succeeds());
  EXPECT_THAT(view_->sourceText(), Eq("<!--new-->" + InSvg("<g/>")));
  EXPECT_THAT(DifferencesInNodes(*view_), IsEmpty());
}

TEST_F(OutsideOfACreatedRootTest, CanBeEditedInSource) {
  ASSERT_THAT(view_, Succeeds());
  const std::vector<TextEdit> edits = {{"<svg", "<!--a--><svg"},
                                       {"</svg>", "</svg><!--b-->"},
                                       {"<!--b-->", "<!--c--><?foo d?>"},
                                       {"<g/>", "<g class=\"e\"/>"},
                                       {"<!--a-->", ""}};
  for (const TextEdit& edit : edits) {
    SCOPED_TRACE(edit.replacement);
    EXPECT_THAT(ApplyToPane(*view_, edit), IsAccepted());
    EXPECT_THAT(DifferencesInContent(*view_), IsEmpty());
    EXPECT_THAT(DifferencesInNodes(*view_), IsEmpty());
  }
}

TEST_F(OutsideOfACreatedRootTest, CanBeEditedOnCanvas) {
  ASSERT_THAT(view_, Succeeds());
  xml::XMLDocument tree = document_.xmlDocument();
  const xml::XMLNode svg = ChildOfType(tree, xml::XMLNode::Type::Element);
  EXPECT_THAT(tree.root().insertBefore(xml::XMLNode::CreateCommentNode(tree, "a"), svg),
              Succeeds());
  EXPECT_THAT(tree.root().appendChild(xml::XMLNode::CreateCommentNode(tree, "b")), Succeeds());
  EXPECT_THAT(view_->sourceText(), Eq("<!--new--><!--a-->" + InSvg("<g/>") + "<!--b-->"));
  EXPECT_THAT(DifferencesInNodes(*view_), IsEmpty());
}

/// A second document type declaration, with text in it that looks like its end.
struct SecondDoctypeCase {
  std::string name;
  std::string subset;

  friend std::ostream& operator<<(std::ostream& os, const SecondDoctypeCase& param) {
    return os << param.name;
  }
};

constexpr std::string_view kEmptyRoot = "<svg xmlns=\"http://www.w3.org/2000/svg\"/>";

/// Only the first declaration declares entities, but the parser and the source view have to find
/// the same end for the second one too. Otherwise an edit changes the element or the comment in it.
class BehindASecondDoctypeTest : public testing::TestWithParam<SecondDoctypeCase> {
protected:
  std::string doctypes_ = "<!DOCTYPE svg><!DOCTYPE svg [" + GetParam().subset + "]>";
  SourceView view_ = OpenView(doctypes_ + "<!--behind it-->" + std::string(kEmptyRoot));
};

TEST_P(BehindASecondDoctypeTest, AttributeIsWrittenIntoTheRoot) {
  EXPECT_THAT(view_.document().svgElement().setAttribute("fill", "green"), Succeeds());
  EXPECT_THAT(view_.sourceText(),
              Eq(doctypes_ + "<!--behind it-->" +
                 ApplyToText(std::string(kEmptyRoot), {"/>", " fill=\"green\"/>"})));
  EXPECT_THAT(DifferencesInContent(view_), IsEmpty());
}

TEST_P(BehindASecondDoctypeTest, CommentIsRemoved) {
  xml::XMLDocument tree = view_.document().xmlDocument();
  EXPECT_THAT(tree.root().removeChild(ChildOfType(tree, xml::XMLNode::Type::Comment)), Succeeds());
  EXPECT_THAT(view_.sourceText(), Eq(doctypes_ + std::string(kEmptyRoot)));
  EXPECT_THAT(DifferencesInContent(view_), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Subsets, BehindASecondDoctypeTest,
    testing::Values(SecondDoctypeCase{"EndInAValue", "<!ENTITY e \"]><!--inner--><svg/>\">"},
                    SecondDoctypeCase{"EndInAComment", "<!--]><svg/>--><!--inner-->"},
                    SecondDoctypeCase{"EndInAProcessingInstruction", "<?p ]><!--inner--><svg/>?>"},
                    SecondDoctypeCase{"OpeningBracketInAValue", "<!ENTITY e \"[\">"},
                    SecondDoctypeCase{"OpeningBracketInAComment", "<!--[-->"},
                    SecondDoctypeCase{"GreaterThanInAValue", "<!ENTITY e \">\">"}),
    [](const testing::TestParamInfo<SecondDoctypeCase>& info) { return info.param.name; });

/// Without the declarations, the references would mean something else.
TEST(OutsideRemove, KeepsADoctypeWhoseEntitiesAreUsed) {
  SourceView view = OpenView(std::string(kDoctype) + InSvg("<g class=\"&e;\"/>"));
  xml::XMLDocument tree = view.document().xmlDocument();
  const ViewState before = StateOf(view);
  EXPECT_THAT(tree.root().removeChild(ChildOfType(tree, xml::XMLNode::Type::DocType)),
              IsDomError(DomErrorType::OperationError));
  EXPECT_THAT(StateOf(view), Eq(before));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
}

/// A comment that was in the root element before is written with its new text.
TEST(OutsideMove, WritesTheNewText) {
  SourceView view = OpenView("<!--a-->" + InSvg("<!--c-->"));
  xml::XMLDocument tree = view.document().xmlDocument();
  xml::XMLNode root = tree.root();
  xml::XMLNode svg = ChildOfType(tree, xml::XMLNode::Type::Element);
  xml::XMLNode comment = CommentIn(svg, "c");
  EXPECT_THAT(root.appendChild(comment), Succeeds());
  comment.setValue("new");
  EXPECT_THAT(svg.appendChild(comment), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq("<!--a-->" + InSvg("<!--new-->")));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

}  // namespace
}  // namespace donner::svg::source
