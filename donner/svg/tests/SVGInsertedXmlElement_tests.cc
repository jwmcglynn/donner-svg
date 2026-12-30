/// @file
/// Elements inserted into an SVG document through \ref donner::xml::XMLNode behave like the same
/// elements in parsed source.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "donner/base/DomError.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/ThreadingConfig.h"
#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLNodeTypeComponent.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/XMLWriter.h"
#include "donner/base/xml/components/TreeMutationContext.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/AllSVGElements.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/properties/PropertyRegistry.h"
#include "donner/svg/renderer/Renderer.h"
#include "donner/svg/source/SourceView.h"

using testing::ElementsAre;
using testing::Eq;
using testing::Ne;
using testing::Optional;

namespace donner::svg {
namespace {

using editor::tests::CompareBitmapToBitmap;
using editor::tests::PixelmatchIdentityParams;

source::SourceView OpenView(std::string_view source) {
  ParseWarningSink sink = ParseWarningSink::Disabled();
  ParseResult<source::SourceView> result = source::SourceView::Open(source, sink);
  EXPECT_THAT(result, NoParseError());
  return std::move(result.result());
}

SVGDocument ParseSVG(std::string_view source) {
  ParseWarningSink sink = ParseWarningSink::Disabled();
  ParseResult<SVGDocument> result = parser::SVGParser::ParseSVG(source, sink);
  EXPECT_THAT(result, NoParseError());
  return std::move(result.result());
}

/// A document with \p content next to an existing `<rect>`.
std::string Source(std::string_view content) {
  return R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:s="http://www.w3.org/2000/svg" )"
         R"(xmlns:f="urn:foreign" width="64" height="64"><g id="to">)" +
         std::string(content) + R"(</g><rect id="last" y="50" width="4" height="4"/></svg>)";
}

xml::XMLNode XmlNode(const SVGElement& element) {
  return xml::XMLNode::TryCast(element.unsafeEntityHandle()).value();
}

/// Copy \p node to \p document through the public XML API.
xml::XMLNode CopyNode(xml::XMLDocument& document, const xml::XMLNode& node) {
  if (node.type() == xml::XMLNode::Type::Data) {
    return xml::XMLNode::CreateDataNode(document, node.value().value());
  }
  xml::XMLNode copy = xml::XMLNode::CreateElementNode(document, node.tagName());
  for (const xml::XMLQualifiedNameRef& name : node.attributes()) {
    copy.setAttribute(name, node.getAttribute(name).value());
  }
  for (auto child = node.firstChild(); child; child = child->nextSibling()) {
    copy.appendChild(CopyNode(document, *child));
  }
  return copy;
}

enum class Order {
  SubtreeFirst,  //!< Build the subtree, then insert it.
  ParentFirst,   //!< Insert each element, then add its children to it. Elements with text are
                 //!< inserted complete: text added to an inserted element does not change it.
};

bool HasText(const xml::XMLNode& node) {
  for (auto child = node.firstChild(); child; child = child->nextSibling()) {
    if (child->type() == xml::XMLNode::Type::Data) {
      return true;
    }
  }
  return false;
}

void InsertCopy(xml::XMLDocument& document, xml::XMLNode parent, const xml::XMLNode& node,
                Order order) {
  if (order == Order::SubtreeFirst || node.type() != xml::XMLNode::Type::Element || HasText(node)) {
    parent.appendChild(CopyNode(document, node));
    return;
  }
  xml::XMLNode copy = xml::XMLNode::CreateElementNode(document, node.tagName());
  for (const xml::XMLQualifiedNameRef& name : node.attributes()) {
    copy.setAttribute(name, node.getAttribute(name).value());
  }
  parent.appendChild(copy);
  for (auto child = node.firstChild(); child; child = child->nextSibling()) {
    InsertCopy(document, copy, *child, order);
  }
}

RendererBitmap Render(SVGDocument& document) {
  Renderer renderer;
  renderer.draw(document);
  return renderer.takeSnapshot();
}

/// The document of \ref Source, with \p content inserted into `#to` through the XML API.
SVGDocument InsertedDocument(std::string_view content, Order order = Order::SubtreeFirst) {
  SVGDocument document = ParseSVG(Source(""));
  (void)Render(document);  // The insertion must also update a document that was already drawn.
  const std::string source = Source(content);
  xml::XMLDocument contentDocument =
      xml::XMLParser::Parse(source, xml::XMLParser::Options::ParseAll()).result();
  const xml::XMLNode from = contentDocument.root().firstChild()->firstChild().value();
  xml::XMLDocument xmlDocument = document.xmlDocument();
  xml::XMLNode to = XmlNode(document.querySelector("#to").value());
  for (auto child = from.firstChild(); child; child = child->nextSibling()) {
    InsertCopy(xmlDocument, to, *child, order);
  }
  return document;
}

/// Type, name, attributes and computed style of \p element and its descendants, one line each.
std::vector<std::string> Describe(const SVGElement& element, const std::string& indent = "") {
  std::map<std::string, std::string> attributes;
  for (const xml::XMLQualifiedNameRef& name : element.attributes()) {
    attributes.emplace(name.toString(), element.getAttribute(name).value().str());
  }
  std::ostringstream line;
  line << indent << element.type() << " " << element.tagName().toString();
  for (const auto& [name, value] : attributes) {
    line << " " << name << "=" << value;
  }
  line << " | fill=" << element.getComputedStyle().fill.get().value()
       << " opacity=" << element.getComputedStyle().opacity.get().value();
  std::vector<std::string> result{line.str()};
  for (auto child = element.firstChild(); child; child = child->nextSibling()) {
    for (std::string& descendant : Describe(*child, indent + "  ")) {
      result.push_back(std::move(descendant));
    }
  }
  return result;
}

std::vector<ElementType> ChildTypes(const SVGElement& element) {
  std::vector<ElementType> types;
  for (auto child = element.firstChild(); child; child = child->nextSibling()) {
    types.push_back(child->type());
  }
  return types;
}

/// Contents of `#to`. All views refer to string literals.
struct InsertedContent {
  std::string_view name;
  std::string_view content;
};

class SVGInsertedXmlElementTest : public testing::TestWithParam<InsertedContent> {};

constexpr InsertedContent kContents[] = {
    {"Rect", R"(<rect id="a" class="b" x="5" y="6" width="20" height="10" fill="red"/>)"},
    {"Group", R"svg(<g opacity="0.5" transform="translate(5)"><path d="M 0 0 h 9 v 9 z"/></g>)svg"},
    {"AttributesThatDoNotParse",
     R"(<g fill="red" stroke="blue"><rect width="20" height="20" fill="bogus"/>)"
     R"(<rect y="25" rx="bogus" width="20" height="9"/><polyline points="1,40 9,40 x"/>)"
     R"(<text x="5 bogus" y="60" stroke="bogus">T</text></g>)"},
    {"Unknown", R"(<wrapper id="w" class="k"><rect width="20" height="20"/></wrapper>)"},
    {"Prefix", R"(<s:rect width="20" height="20" style="fill: blue"/>)"},
    {"ForeignNamespace", R"(<f:rect width="20" height="20"><rect width="9" height="9"/></f:rect>)"},
    {"Text", R"(<text x="4" y="40" font-size="20">a<tspan fill="red">b</tspan>c</text>)"},
    {"Style", R"(<style>rect { fill: green } #last { opacity: 0.5 }</style>)"},
    {"StyleWithOtherMedia",
     R"(<style type="text/css" media="print" title="t">rect { fill: green }</style>)"},
    {"ConditionalProcessing",
     R"(<rect width="20" height="20" fill="red" requiredExtensions="urn:unknown"/>)"
     R"(<rect y="25" width="20" height="20" fill="red" requiredExtensions=""/>)"
     R"(<rect x="25" width="20" height="20" fill="blue" systemLanguage="en, de"/>)"},
    {"Link", R"(<a href="#last" target="_blank"><rect width="20" height="20"/></a>)"},
    {"Title", R"(<title>A title</title><desc>A description</desc>)"},
    {"Gradient",
     R"(<linearGradient id="g"><stop stop-color="red"/><stop offset="1" stop-color="blue"/>)"
     R"svg(</linearGradient><rect width="40" height="40" fill="url(#g)"/>)svg"},
    {"Use", R"(<defs><circle id="c" r="8" cx="9" cy="9"/></defs><use href="#c" x="10"/>)"},
    {"Image",
     R"(<image width="20" height="20" href="data:image/png;base64,)"
     R"(iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5E)"
     R"(rkJggg=="/>)"},
    {"InvalidAttribute",
     R"(<text fill="no color" y="40" font-size="20">a</text><wrapper fill="?" id="w"/>)"},
};

TEST_P(SVGInsertedXmlElementTest, EqualsTheParsedElement) {
  SVGDocument parsed = ParseSVG(Source(GetParam().content));
  const std::vector<std::string> expected = Describe(parsed.svgElement());
  const RendererBitmap expectedBitmap = Render(parsed);

  for (const Order order : {Order::SubtreeFirst, Order::ParentFirst}) {
    SCOPED_TRACE(order == Order::SubtreeFirst ? "subtree first" : "parent first");
    SVGDocument inserted = InsertedDocument(GetParam().content, order);
    EXPECT_THAT(Describe(inserted.svgElement()), testing::ElementsAreArray(expected));
    CompareBitmapToBitmap(Render(inserted), expectedBitmap,
                          "inserted_xml_" + std::string(GetParam().name),
                          PixelmatchIdentityParams());
  }
}

INSTANTIATE_TEST_SUITE_P(Contents, SVGInsertedXmlElementTest, testing::ValuesIn(kContents),
                         [](const auto& info) { return std::string(info.param.name); });

TEST(SVGInsertedXmlElement, IsTheTypedElement) {
  SVGDocument document = InsertedDocument(R"(<rect id="a" class="b" width="20" height="10"/>)");
  const SVGElement element = document.querySelector("#a").value();
  ASSERT_THAT(element.type(), Eq(ElementType::Rect));
  EXPECT_THAT(element.cast<SVGRectElement>().width(), Eq(Lengthd(20)));
  EXPECT_THAT(element.parentElement(), Optional(Eq(document.querySelector("#to").value())));
  EXPECT_THAT(document.querySelector(".b"), Optional(Eq(element)));
  EXPECT_THAT(document.getElementById("a"), Optional(Eq(element)));
}

TEST(SVGInsertedXmlElement, WrapperIsVisibleToQueriesAndTraversal) {
  SVGDocument document = ParseSVG(Source(R"(<rect id="r"/>)"));
  xml::XMLDocument xmlDocument = document.xmlDocument();
  const SVGElement rect = document.querySelector("#r").value();
  const SVGElement to = document.querySelector("#to").value();
  xml::XMLNode wrapper = xml::XMLNode::CreateElementNode(xmlDocument, "wrapper");
  XmlNode(to).insertBefore(wrapper, XmlNode(rect));
  wrapper.appendChild(XmlNode(rect));

  const std::optional<SVGElement> element = document.querySelector("wrapper");
  ASSERT_THAT(element, Ne(std::nullopt));
  EXPECT_THAT(element->type(), Eq(ElementType::Unknown));
  EXPECT_THAT(rect.parentElement(), Optional(Eq(*element)));
  EXPECT_THAT(rect.closest(":not(rect)"), Optional(Eq(*element)));
  EXPECT_THAT(to.firstChild(), Optional(Eq(*element)));
  EXPECT_THAT(element->firstChild(), Optional(Eq(rect)));
}

TEST(SVGInsertedXmlElement, ReplaceChildBuildsTheNewElement) {
  SVGDocument document = ParseSVG(Source(R"(<rect id="r" width="5" height="5"/>)"));
  xml::XMLDocument xmlDocument = document.xmlDocument();
  xml::XMLNode circle = xml::XMLNode::CreateElementNode(xmlDocument, "circle");
  circle.setAttribute("r", "9");
  XmlNode(document.querySelector("#to").value())
      .replaceChild(circle, XmlNode(document.querySelector("#r").value()));

  EXPECT_THAT(document.querySelector("#r"), Eq(std::nullopt));
  EXPECT_THAT(document.querySelector("circle")->cast<SVGCircleElement>().r(), Eq(Lengthd(9)));
}

// The namespace of an element can depend on its ancestors, so a subtree gets its types when it is
// inserted into the document.
TEST(SVGInsertedXmlElement, DetachedSubtreeIsBuiltOnInsertion) {
  SVGDocument document = ParseSVG(Source(R"(<rect id="r" width="5" height="5"/>)"));
  xml::XMLDocument xmlDocument = document.xmlDocument();
  const SVGElement rect = document.querySelector("#r").value();
  xml::XMLNode wrapper = xml::XMLNode::CreateElementNode(xmlDocument, "g");
  wrapper.appendChild(XmlNode(rect));
  EXPECT_THAT(rect.parentElement(), Eq(std::nullopt));

  XmlNode(document.querySelector("#to").value()).appendChild(wrapper);
  ASSERT_THAT(rect.parentElement(), Ne(std::nullopt));
  EXPECT_THAT(rect.parentElement()->type(), Eq(ElementType::G));
}

TEST(SVGInsertedXmlElement, MoveKeepsTypedValuesAndUnknownElements) {
  SVGDocument document =
      ParseSVG(Source(R"(<rect id="r" width="5" height="5"/><g xmlns="urn:x"><rect id="u"/></g>)"));
  SVGRectElement rect = document.querySelector("#r")->cast<SVGRectElement>();
  const SVGElement unknown = document.querySelector("#u").value();
  rect.setWidth(Lengthd(7));

  xml::XMLNode root = XmlNode(document.svgElement());
  root.appendChild(XmlNode(rect));
  root.appendChild(XmlNode(unknown));
  EXPECT_THAT(rect.width(), Eq(Lengthd(7)));
  EXPECT_THAT(rect.parentElement(), Optional(Eq(SVGElement(document.svgElement()))));
  EXPECT_THAT(unknown.type(), Eq(ElementType::Unknown));

  XmlNode(rect).remove();
  root.appendChild(XmlNode(rect));
  EXPECT_THAT(rect.width(), Eq(Lengthd(7)));
}

// The texts around the removed element are one text in the source, but stay two nodes.
TEST(SVGInsertedXmlElement, ReinsertedChildrenKeepTheirIdentity) {
  std::string children = R"(<rect id="same"/><circle id="same"/><rect id="same"/><rect id=""/>)";
  constexpr int kElements = 5000;
  for (int i = 0; i < kElements; ++i) {
    children += "<b/>";
  }
  for (int i = 0; i < kElements; ++i) {
    children += "<b id=\"i" + std::to_string(i) + "\"/>";
  }
  source::SourceView view = OpenView(R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="g">x<a/>y)" +
                                     children + "</g></svg>");
  SVGDocument& document = view.document();
  SVGElement group = *document.querySelector("#g");
  group.remove();
  group.firstChild()->remove();
  std::vector<SVGElement> withId;
  for (std::optional<SVGElement> child = group.firstChild(); child; child = child->nextSibling()) {
    if (!child->id().empty()) {
      withId.push_back(*child);
    }
  }
  ASSERT_THAT(withId, testing::SizeIs(kElements + 3));

  document.svgElement().appendChild(group);
  std::vector<SVGElement> after;
  for (std::optional<SVGElement> child = group.firstChild(); child; child = child->nextSibling()) {
    if (!child->id().empty()) {
      after.push_back(*child);
    }
  }
  EXPECT_TRUE(after == withId);
  EXPECT_THAT(view.sourceText(), testing::HasSubstr(">xy" + children + "</g>"));
}

TEST(SVGInsertedXmlElement, TextChangeUpdatesEmptyRules) {
  SVGDocument document =
      ParseSVG(Source(R"(<style>wrapper:empty + rect { stroke-width: 7 }</style><rect id="r"/>)"));
  xml::XMLDocument xmlDocument = document.xmlDocument();
  const SVGElement rect = document.querySelector("#r").value();
  xml::XMLNode wrapper = xml::XMLNode::CreateElementNode(xmlDocument, "wrapper");
  XmlNode(rect).parentElement().value().insertBefore(wrapper, XmlNode(rect));
  xml::XMLNode text = xml::XMLNode::CreateDataNode(xmlDocument, "");
  wrapper.appendChild(text);
  (void)Render(document);
  EXPECT_THAT(rect.getComputedStyle().strokeWidth.get(), Optional(Eq(Lengthd(7))));

  text.setValue("x");
  (void)Render(document);
  EXPECT_THAT(rect.getComputedStyle().strokeWidth.get(), Optional(Eq(Lengthd(1))));
}

TEST(SVGInsertedXmlElement, InsertedAndMovedTextUpdatesEmptyRules) {
  SVGDocument document =
      ParseSVG(Source(R"(<style>wrapper:empty + rect { stroke-width: 7 }</style>)"
                      R"(<other id="o"/><wrapper id="w"/><rect id="r"/>)"));
  xml::XMLDocument xmlDocument = document.xmlDocument();
  const SVGElement rect = document.querySelector("#r").value();
  xml::XMLNode wrapper = XmlNode(document.querySelector("#w").value());
  xml::XMLNode other = XmlNode(document.querySelector("#o").value());
  (void)Render(document);
  EXPECT_THAT(rect.getComputedStyle().strokeWidth.get(), Optional(Eq(Lengthd(7))));

  xml::XMLNode text = xml::XMLNode::CreateDataNode(xmlDocument, "x");
  wrapper.appendChild(text);
  (void)Render(document);
  EXPECT_THAT(rect.getComputedStyle().strokeWidth.get(), Optional(Eq(Lengthd(1))));

  other.appendChild(text);
  (void)Render(document);
  EXPECT_THAT(rect.getComputedStyle().strokeWidth.get(), Optional(Eq(Lengthd(7))));
}

// A document parsed from an XML tree has no source text, so SVGElement changes the tree directly.
TEST(SVGInsertedXmlElement, InsertingATypedElementBuildsItsXmlChildren) {
  for (const bool hasSource : {false, true}) {
    SCOPED_TRACE(hasSource ? "with source" : "without source");
    const std::string source = Source(R"(<g id="moved"/>)");
    ParseWarningSink sink = ParseWarningSink::Disabled();
    SVGDocument document = hasSource ? ParseSVG(source) : [&] {
      xml::XMLDocument tree;
      xml::XMLDocument parsed = xml::XMLParser::Parse(source).result();
      tree.root().appendChild(CopyNode(tree, parsed.root().firstChild().value()));
      return parser::SVGParser::ParseXMLDocument(std::move(tree), sink).result();
    }();
    SVGElement moved = document.querySelector("#moved").value();
    moved.remove();
    xml::XMLDocument xmlDocument = document.xmlDocument();
    XmlNode(moved).appendChild(xml::XMLNode::CreateElementNode(xmlDocument, "circle"));
    EXPECT_THAT(moved.firstChild(), Eq(std::nullopt));

    document.svgElement().appendChild(moved);
    ASSERT_THAT(moved.firstChild(), Ne(std::nullopt));
    EXPECT_THAT(moved.firstChild()->type(), Eq(ElementType::Circle));
  }
}

/// How a typed element is put into a document with a source view.
struct TypedInsertion {
  std::string_view name;
  /// Puts \p element into `#to`, which contains `#old`.
  Expected<void, DomError> (*insert)(SVGDocument& document, const SVGElement& element);

  friend std::ostream& operator<<(std::ostream& os, const TypedInsertion& value) {
    return os << value.name;
  }
};

class SVGInsertedXmlElementViewTest : public testing::TestWithParam<TypedInsertion> {};

TEST_P(SVGInsertedXmlElementViewTest, BuildsTheXmlChildrenOfATypedElement) {
  source::SourceView view = OpenView(Source(R"(<rect id="old"/>)"));
  SVGDocument& document = view.document();
  const SVGGElement group = SVGGElement::Create(document);
  xml::XMLDocument xmlDocument = document.xmlDocument();
  xml::XMLNode wrapper = xml::XMLNode::CreateElementNode(xmlDocument, "g");
  xml::XMLNode circle = xml::XMLNode::CreateElementNode(xmlDocument, "circle");
  circle.setAttribute("r", "9");
  ASSERT_THAT(wrapper.appendChild(circle), Succeeds());
  ASSERT_THAT(xml::XMLNode::CreateElementNodeOn(xmlDocument, group.unsafeEntityHandle(), "g")
                  .appendChild(wrapper),
              Succeeds());

  ASSERT_THAT(GetParam().insert(document, group), Succeeds());

  EXPECT_THAT(view.sourceText(), testing::HasSubstr(R"(<g><g><circle r="9"/></g></g>)"));
  ASSERT_THAT(group.firstChild(), Ne(std::nullopt));
  EXPECT_THAT(group.firstChild()->type(), Eq(ElementType::G));
  const std::optional<SVGElement> built = document.querySelector("circle");
  ASSERT_THAT(built, Ne(std::nullopt));
  ASSERT_THAT(built->type(), Eq(ElementType::Circle));
  EXPECT_THAT(built->cast<SVGCircleElement>().r(), Eq(Lengthd(9)));
}

INSTANTIATE_TEST_SUITE_P(
    Insertions, SVGInsertedXmlElementViewTest,
    testing::Values(TypedInsertion{"AppendChild",
                                   [](SVGDocument& document, const SVGElement& element) {
                                     return document.querySelector("#to")->appendChild(element);
                                   }},
                    TypedInsertion{"InsertBefore",
                                   [](SVGDocument& document, const SVGElement& element) {
                                     return document.querySelector("#to")->insertBefore(
                                         element, document.querySelector("#old"));
                                   }},
                    TypedInsertion{"ReplaceChild",
                                   [](SVGDocument& document, const SVGElement& element) {
                                     return document.querySelector("#to")->replaceChild(
                                         element, document.querySelector("#old").value());
                                   }}),
    [](const testing::TestParamInfo<TypedInsertion>& info) {
      return std::string(info.param.name);
    });

// Direct XML insertions are reported through TreeMutationContext::directChange.
TEST(SVGInsertedXmlElement, OnlyDirectInsertionsAreReported) {
  source::SourceView view = OpenView(Source(R"(<rect id="r"/>)"));
  SVGDocument& document = view.document();
  auto& context = document.unsafeRegistry().ctx().get<donner::components::TreeMutationContext>();
  int reports = 0;
  context.directChange = [&reports, next = context.directChange](
                             const std::function<void()>& change, EntityHandle insertedNode) {
    ++reports;
    next(change, insertedNode);
  };

  const SVGElement to = document.querySelector("#to").value();
  const std::size_t start = view.sourceText().find(R"(<rect id="r"/>)");
  const source::SourceEditResult edit = view.applyEdit(source::SourceEdit{
      .start = start,
      .end = start,
      .replacement = "<g><circle/></g>",
      .expectedVersion = view.sourceVersion(),
  });
  EXPECT_TRUE(edit.accepted);
  SVGElement(to).appendChild(document.querySelector("circle").value());
  SVGElement(to).appendChild(SVGTextElement::Create(document));
  EXPECT_THAT(reports, Eq(0));

  // Building the element does not report anything again.
  xml::XMLDocument xmlDocument = document.xmlDocument();
  const xml::XMLDocument content = xml::XMLParser::Parse("<title>A title</title>").result();
  const xml::XMLNode title = CopyNode(xmlDocument, content.root().firstChild().value());
  reports = 0;
  XmlNode(to).appendChild(title);
  EXPECT_THAT(reports, Eq(1));
  EXPECT_THAT(document.querySelector("title")->cast<SVGTitleElement>().textContent(),
              Eq("A title"));
}

/// A replacement and a move are reported once as well, with the node that is inserted.
TEST(SVGInsertedXmlElement, EachDirectInsertionIsReportedOnce) {
  source::SourceView view = OpenView(Source(R"(<rect id="r"/><circle/>)"));
  SVGDocument& document = view.document();
  auto& context = document.unsafeRegistry().ctx().get<donner::components::TreeMutationContext>();
  std::vector<std::string> reports;
  context.directChange = [&reports, next = context.directChange](
                             const std::function<void()>& change, EntityHandle insertedNode) {
    const xml::XMLNode node = xml::XMLNode::TryCast(insertedNode).value();
    const bool wasInTree = node.parentElement().has_value();
    next(change, insertedNode);
    reports.push_back(node.tagName().toString() + (wasInTree ? " moved" : ""));
  };

  xml::XMLDocument xmlDocument = document.xmlDocument();
  xml::XMLNode to = XmlNode(document.querySelector("#to").value());
  const xml::XMLNode rect = XmlNode(document.querySelector("#r").value());
  xml::XMLNode group = xml::XMLNode::CreateElementNode(xmlDocument, "g");
  group.appendChild(xml::XMLNode::CreateElementNode(xmlDocument, "path"));
  to.insertBefore(group, rect);
  to.replaceChild(xml::XMLNode::CreateElementNode(xmlDocument, "line"), rect);
  to.appendChild(group);
  EXPECT_THAT(reports, ElementsAre("path", "g", "line", "g moved"));
  EXPECT_THAT(view.sourceText(),
              testing::HasSubstr(R"(<g id="to"><line/><circle/><g><path/></g></g>)"));

  reports.clear();
  to.removeChild(group);
  to.setAttribute("opacity", "1");
  EXPECT_THAT(reports, testing::IsEmpty());
}

TEST(SVGInsertedXmlElement, RefusedTextLeavesTheElementAndItsSiblings) {
  parser::SVGParser::Options options;
  options.maximumContentProjectionChunks = 2;
  ParseWarningSink sink = ParseWarningSink::Disabled();
  SVGDocument document = parser::SVGParser::ParseSVG(Source(""), sink, options).result();
  xml::XMLDocument xmlDocument = document.xmlDocument();
  xml::XMLNode group = xml::XMLNode::CreateElementNode(xmlDocument, "g");
  xml::XMLNode text = xml::XMLNode::CreateElementNode(xmlDocument, "text");
  text.setAttribute("x", "5");
  for (int i = 0; i < 3; ++i) {
    text.appendChild(xml::XMLNode::CreateDataNode(xmlDocument, "a"));
  }
  group.appendChild(text);
  group.appendChild(xml::XMLNode::CreateElementNode(xmlDocument, "circle"));
  XmlNode(document.querySelector("#to").value()).appendChild(group);

  const std::optional<SVGElement> inserted = document.querySelector("text");
  ASSERT_THAT(inserted, Ne(std::nullopt));
  const auto element = inserted->cast<SVGTextElement>();
  EXPECT_THAT(element.textContent(), Eq("aaa"));
  EXPECT_THAT(element.xList(), ElementsAre(Lengthd(5)));
  EXPECT_THAT(document.querySelector("text + circle"), Ne(std::nullopt));
}

TEST(SVGInsertedXmlElement, RefusedPayloadsLeaveTheElements) {
  parser::SVGParser::Options options;
  options.maximumParsedPayloadSize = 16 * 1024;
  ParseWarningSink sink = ParseWarningSink::Disabled();
  SVGDocument document = parser::SVGParser::ParseSVG(Source(""), sink, options).result();
  xml::XMLDocument xmlDocument = document.xmlDocument();
  xml::XMLNode to = XmlNode(document.querySelector("#to").value());

  std::string rules;
  std::string points;
  for (int i = 0; i < 2000; ++i) {
    rules += "#last { fill: red }\n";
    points += "1,2 ";
  }
  xml::XMLNode style = xml::XMLNode::CreateElementNode(xmlDocument, "style");
  style.appendChild(xml::XMLNode::CreateDataNode(xmlDocument, std::string_view(rules)));
  to.appendChild(style);
  xml::XMLNode polygon = xml::XMLNode::CreateElementNode(xmlDocument, "polygon");
  polygon.setAttribute("points", points);
  to.appendChild(polygon);

  EXPECT_THAT(document.querySelector("#last")->getComputedStyle().fill.get(),
              Optional(Eq(PaintServer(PaintServer::Solid(css::Color(css::RGBA(0, 0, 0, 255)))))));
  const std::optional<SVGElement> inserted = document.querySelector("style + polygon");
  ASSERT_THAT(inserted, Ne(std::nullopt));
  EXPECT_THAT(inserted->cast<SVGPolygonElement>().points().size(), Eq(0u));
}

constexpr std::string_view kGreenRule = "#last { fill: rgb(0, 128, 0) }";

/// A `<style>` with \p text that is not inserted yet.
xml::XMLNode CreateStyle(SVGDocument& document, std::string_view text) {
  xml::XMLDocument xmlDocument = document.xmlDocument();
  xml::XMLNode style = xml::XMLNode::CreateElementNode(xmlDocument, "style");
  if (!text.empty()) {
    style.appendChild(xml::XMLNode::CreateDataNode(xmlDocument, text));
  }
  return style;
}

/// Bytes that all stylesheets of \p document reserve.
std::size_t StylesheetBytes(SVGDocument& document) {
  return document.registry()
      .ctx()
      .get<components::ParsedPayloadResourceBudget>()
      .securityStats()
      .stylesheetBytes;
}

std::size_t RuleCount(const SVGElement& style) {
  return style.unsafeEntityHandle()
      .get<components::StylesheetComponent>()
      .stylesheet.rules()
      .size();
}

std::optional<PaintServer> FillOfLast(SVGDocument& document) {
  return document.querySelector("#last")->getComputedStyle().fill.get();
}

testing::Matcher<std::optional<PaintServer>> IsColor(css::RGBA color) {
  return Optional(Eq(PaintServer(PaintServer::Solid(css::Color(color)))));
}

TEST(SVGInsertedXmlElement, StyleKeepsOneStylesheetWhenItIsMoved) {
  SVGDocument parsed = ParseSVG(Source("<style>" + std::string(kGreenRule) + "</style>"));
  const std::size_t expectedBytes = StylesheetBytes(parsed);
  ASSERT_THAT(expectedBytes, testing::Gt(0u));

  SVGDocument document = ParseSVG(Source(""));
  xml::XMLNode to = XmlNode(document.querySelector("#to").value());
  xml::XMLNode root = XmlNode(document.svgElement());
  xml::XMLNode node = CreateStyle(document, kGreenRule);
  ASSERT_THAT(StylesheetBytes(document), Eq(0u));

  const auto expectOneStylesheet = [&](std::string_view step) {
    SCOPED_TRACE(step);
    const std::optional<SVGElement> style = document.querySelector("style");
    ASSERT_THAT(style, Ne(std::nullopt));
    EXPECT_THAT(RuleCount(*style), Eq(1u));
    EXPECT_THAT(StylesheetBytes(document), Eq(expectedBytes));
    EXPECT_THAT(FillOfLast(document), IsColor(css::RGBA(0, 128, 0, 255)));
  };

  to.appendChild(node);
  expectOneStylesheet("inserted");
  std::optional<SVGElement> style = document.querySelector("style");
  ASSERT_THAT(style, Ne(std::nullopt));

  root.appendChild(node);
  expectOneStylesheet("moved to another parent");

  node.remove();
  EXPECT_THAT(FillOfLast(document), IsColor(css::RGBA(0, 0, 0, 255)));
  EXPECT_THAT(StylesheetBytes(document), Eq(expectedBytes));
  to.appendChild(node);
  expectOneStylesheet("removed and inserted again");

  xml::XMLDocument xmlDocument = document.xmlDocument();
  xml::XMLNode group = xml::XMLNode::CreateElementNode(xmlDocument, "g");
  group.appendChild(node);
  root.appendChild(group);
  expectOneStylesheet("moved in a new parent");

  style->remove();
  style.reset();
  EXPECT_THAT(StylesheetBytes(document), Eq(0u));
}

TEST(SVGInsertedXmlElement, AccessorsReadTheInsertedAttributes) {
  for (const Order order : {Order::SubtreeFirst, Order::ParentFirst}) {
    SCOPED_TRACE(order == Order::SubtreeFirst ? "subtree first" : "parent first");
    SVGDocument document = InsertedDocument(
        R"(<style type="text/css" media="screen" title="Theme">rect { opacity: 0.5 }</style>)"
        R"(<a href="#last" target="_blank"><rect id="r" requiredExtensions=" urn:a  urn:b ")"
        R"( systemLanguage="en, de"/><circle requiredExtensions=""/></a>)",
        order);

    SVGStyleElement style = document.querySelector("style")->cast<SVGStyleElement>();
    EXPECT_THAT(style.stylesheetType(), Eq("text/css"));
    EXPECT_THAT(style.media(), Eq("screen"));
    EXPECT_THAT(style.title(), Eq("Theme"));
    EXPECT_THAT(style.disabled(), testing::IsFalse());

    const SVGAElement link = document.querySelector("a")->cast<SVGAElement>();
    EXPECT_THAT(link.target(), Optional(Eq("_blank")));

    const SVGElement rect = document.querySelector("#r").value();
    EXPECT_THAT(rect.cast<SVGGraphicsElement>().requiredExtensions(),
                HoldsValue(Optional(ElementsAre("urn:a", "urn:b"))));
    EXPECT_THAT(rect.cast<SVGGraphicsElement>().systemLanguage(),
                HoldsValue(Optional(ElementsAre("en", "de"))));
    const auto circle = document.querySelector("circle")->cast<SVGGraphicsElement>();
    EXPECT_THAT(circle.requiredExtensions(), HoldsValue(Optional(testing::IsEmpty())));
    EXPECT_THAT(circle.systemLanguage(), HoldsValue(Eq(std::nullopt)));

    // The stylesheet applies until it is disabled or its media does not match.
    EXPECT_THAT(rect.getComputedStyle().opacity.get(), Optional(0.5));
    style.setDisabled(true);
    EXPECT_THAT(rect.getComputedStyle().opacity.get(), Optional(1.0));
    style.setDisabled(false);
    EXPECT_THAT(rect.getComputedStyle().opacity.get(), Optional(0.5));
    style.setMedia("print");
    EXPECT_THAT(style.media(), Eq("print"));
    EXPECT_THAT(rect.getComputedStyle().opacity.get(), Optional(1.0));
  }
}

TEST(SVGInsertedXmlElement, DisabledStyleStaysDisabledUntilItsTextChanges) {
  source::SourceView view = OpenView(Source(""));
  SVGDocument& document = view.document();
  xml::XMLNode node = CreateStyle(document, kGreenRule);
  XmlNode(document.querySelector("#to").value()).appendChild(node);
  SVGStyleElement style = document.querySelector("style")->cast<SVGStyleElement>();
  ASSERT_THAT(FillOfLast(document), IsColor(css::RGBA(0, 128, 0, 255)));

  const auto expectDisabled = [&](std::string_view step) {
    SCOPED_TRACE(step);
    EXPECT_THAT(style.disabled(), testing::IsTrue());
    EXPECT_THAT(FillOfLast(document), IsColor(css::RGBA(0, 0, 0, 255)));
  };
  style.setDisabled(true);
  expectDisabled("disabled");
  XmlNode(document.svgElement()).appendChild(node);
  expectDisabled("moved through the XML API");
  document.svgElement().appendChild(style);
  expectDisabled("moved through the SVG API");

  const std::size_t offset = view.sourceText().find("128");
  ASSERT_THAT(offset, Ne(std::string_view::npos));
  const source::SourceEditResult edit = view.applyEdit(source::SourceEdit{
      .start = offset,
      .end = offset + 3,
      .replacement = "255",
      .expectedVersion = view.sourceVersion(),
  });
  ASSERT_THAT(edit.accepted, testing::IsTrue());
  EXPECT_THAT(style.disabled(), testing::IsFalse());
  EXPECT_THAT(FillOfLast(document), IsColor(css::RGBA(0, 255, 0, 255)));
}

TEST(SVGInsertedXmlElement, SourceEditOfAStyleThatWasInserted) {
  source::SourceView view = OpenView(Source(""));
  SVGDocument& document = view.document();
  XmlNode(document.querySelector("#to").value()).appendChild(CreateStyle(document, kGreenRule));
  const SVGElement style = document.querySelector("style").value();
  document.svgElement().appendChild(style);
  ASSERT_THAT(FillOfLast(document), IsColor(css::RGBA(0, 128, 0, 255)));

  const std::size_t offset = view.sourceText().find("128");
  ASSERT_THAT(offset, Ne(std::string_view::npos));
  EXPECT_TRUE(view.applyEdit(source::SourceEdit{
                                 .start = offset,
                                 .end = offset + 3,
                                 .replacement = "255",
                                 .expectedVersion = view.sourceVersion(),
                             })
                  .accepted);
  EXPECT_THAT(FillOfLast(document), IsColor(css::RGBA(0, 255, 0, 255)));
  EXPECT_THAT(RuleCount(style), Eq(1u));

  SVGDocument parsed = ParseSVG(view.sourceText());
  EXPECT_THAT(StylesheetBytes(document), Eq(StylesheetBytes(parsed)));
}

TEST(SVGInsertedXmlElement, RefusesTheSameStylesAsASourceEdit) {
  std::string tooLong;
  for (int i = 0; i < 10; ++i) {
    tooLong += "#last { fill: red }";
  }
  const std::string rule(kGreenRule);
  const std::pair<std::string, std::string_view> cases[] = {
      {"<style>" + tooLong + "</style>", "Stylesheet exceeds the document parsed-payload budget"},
      {"<style media='print' class='" + std::string(80 * 1024, 'x') + "'>" + rule + "</style>",
       "Attributes exceed the document parsed-payload budget"},
  };
  source::SourceView::Options viewOptions;
  viewOptions.parseOptions.maximumParsedPayloadSize = 64 * 1024;
  parser::SVGParser::Options options = viewOptions.parseOptions;
  for (const auto& [markup, reason] : cases) {
    SCOPED_TRACE(reason);
    ParseWarningSink sink = ParseWarningSink::Disabled();

    source::SourceView edited =
        source::SourceView::Open(Source("<path/>"), sink, viewOptions).result();
    const std::size_t offset = edited.sourceText().find("</g>");
    const source::SourceEditResult result = edited.applyEdit(source::SourceEdit{
        .start = offset,
        .end = offset,
        .replacement = markup,
        .expectedVersion = edited.sourceVersion(),
    });
    EXPECT_THAT(result.accepted, testing::IsTrue());
    ASSERT_THAT(result.diagnostic, Ne(std::nullopt));
    EXPECT_THAT(std::string(result.diagnostic->reason), testing::HasSubstr(reason));

    SVGDocument document = parser::SVGParser::ParseSVG(Source("<path/>"), sink, options).result();
    xml::XMLDocument contentDocument =
        xml::XMLParser::Parse(markup, xml::XMLParser::Options::ParseAll()).result();
    xml::XMLDocument xmlDocument = document.xmlDocument();
    XmlNode(document.querySelector("#to").value())
        .appendChild(CopyNode(xmlDocument, contentDocument.root().firstChild().value()));
    EXPECT_THAT(RuleCount(document.querySelector("style").value()), Eq(0u));
    EXPECT_THAT(StylesheetBytes(document), Eq(0u));
    EXPECT_THAT(FillOfLast(document), IsColor(css::RGBA(0, 0, 0, 255)));
  }
}

TEST(SVGInsertedXmlElement, StyleWithAnElementChildHasTheRulesOfItsText) {
  const std::string markup =
      "<style>" + std::string(kGreenRule) + "<g>#last { fill: rgb(0, 0, 255) }</g></style>";
  const auto expectOneRule = [](SVGDocument& document, std::string_view step) {
    SCOPED_TRACE(step);
    EXPECT_THAT(RuleCount(document.querySelector("style").value()), Eq(1u));
    EXPECT_THAT(FillOfLast(document), IsColor(css::RGBA(0, 128, 0, 255)));
  };
  SVGDocument parsed = ParseSVG(Source(markup));
  expectOneRule(parsed, "parsed");

  source::SourceView edited = OpenView(Source("<path/>"));
  const std::size_t offset = edited.sourceText().find("</g>");
  ASSERT_THAT(offset, Ne(std::string_view::npos));
  const source::SourceEditResult result = edited.applyEdit(source::SourceEdit{
      .start = offset,
      .end = offset,
      .replacement = markup,
      .expectedVersion = edited.sourceVersion(),
  });
  EXPECT_THAT(result.accepted, testing::IsTrue());
  EXPECT_THAT(result.diagnostic, Eq(std::nullopt));
  expectOneRule(edited.document(), "typed into the source");
  EXPECT_THAT(StylesheetBytes(edited.document()), Eq(StylesheetBytes(parsed)));

  SVGDocument inserted = InsertedDocument(markup);
  expectOneRule(inserted, "inserted as XML nodes");
  EXPECT_THAT(StylesheetBytes(inserted), Eq(StylesheetBytes(parsed)));
}

TEST(SVGInsertedXmlElement, ElementsBelowTheDepthLimitAreNotBuilt) {
  parser::SVGParser::Options options;
  options.maximumTreeDepth = 10;
  ParseWarningSink sink = ParseWarningSink::Disabled();
  SVGDocument document = parser::SVGParser::ParseSVG(Source(""), sink, options).result();
  xml::XMLDocument xmlDocument = document.xmlDocument();
  xml::XMLNode outermost = xml::XMLNode::CreateElementNode(xmlDocument, "a");
  xml::XMLNode innermost = outermost;
  for (int i = 0; i < 100; ++i) {
    xml::XMLNode child = xml::XMLNode::CreateElementNode(xmlDocument, "a");
    innermost.appendChild(child);
    innermost = child;
  }
  XmlNode(document.querySelector("#to").value()).appendChild(outermost);

  // The <svg> and #to use two of the ten levels.
  EXPECT_THAT(document.querySelectorAll("a").size(), Eq(8u));
  (void)Render(document);
}

TEST(SVGInsertedXmlElement, ReplaceChildWithARelatedNode) {
  for (const char* id : {"descendant", "sibling"}) {
    SCOPED_TRACE(id);
    SVGDocument document =
        ParseSVG(Source(R"(<g id="old"><g><rect id="descendant"/></g></g><circle id="sibling"/>)"));
    xml::XMLNode to = XmlNode(document.querySelector("#to").value());
    const std::string selector = std::string("#") + id;
    to.replaceChild(XmlNode(document.querySelector(selector).value()),
                    XmlNode(document.querySelector("#old").value()));
    (void)Render(document);
    EXPECT_THAT(document.querySelector("#old"), Eq(std::nullopt));
    EXPECT_THAT(document.querySelector("#to > :first-child"),
                Optional(Eq(document.querySelector(selector).value())));
  }
}

TEST(SVGInsertedXmlElement, InsertedIntoParsedText) {
  constexpr std::string_view kText = R"(<text id="t" y="40" font-size="20">One</text>)";
  SVGDocument document = ParseSVG(Source(kText));
  xml::XMLDocument xmlDocument = document.xmlDocument();
  xml::XMLNode span = xml::XMLNode::CreateElementNode(xmlDocument, "tspan");
  span.appendChild(xml::XMLNode::CreateDataNode(xmlDocument, "two"));
  XmlNode(document.querySelector("#t").value()).appendChild(span);

  SVGDocument parsed =
      ParseSVG(Source(R"(<text id="t" y="40" font-size="20">One<tspan>two</tspan></text>)"));
  EXPECT_THAT(Describe(document.svgElement()),
              testing::ElementsAreArray(Describe(parsed.svgElement())));
  CompareBitmapToBitmap(Render(document), Render(parsed), "inserted_xml_tspan",
                        PixelmatchIdentityParams());
}

/// Contents of `#g` in the source. They must not have another `<g>`.
std::string GroupSource(const source::SourceView& view) {
  const std::string source(view.sourceText());
  constexpr std::string_view kStart = R"(<g id="g">)";
  const std::size_t start = source.find(kStart);
  return start == std::string::npos
             ? "not in the source"
             : source.substr(start + kStart.size(),
                             source.find("</g>", start) - start - kStart.size());
}

/// Every element with text that is inserted through the XML API writes the text once, also after
/// the element is removed and inserted again.
TEST(SVGInsertedXmlElement, TextIsWrittenWhenTheElementGoesIntoTheSource) {
  constexpr std::string_view kContent =
      "<title>name</title><style>rect{fill:red}</style>"
      R"(<text id="t">One<tspan id="s">two</tspan>three</text>)";
  source::SourceView view = OpenView(Source(""));
  SVGDocument& document = view.document();
  (void)Render(document);
  const std::string source = Source(R"(<g id="g">)" + std::string(kContent) + "</g>");
  xml::XMLDocument contentDocument =
      xml::XMLParser::Parse(source, xml::XMLParser::Options::ParseAll()).result();
  const xml::XMLNode from = contentDocument.root().firstChild()->firstChild().value();
  xml::XMLDocument xmlDocument = document.xmlDocument();
  xml::XMLNode to = XmlNode(document.querySelector("#to").value());
  for (auto child = from.firstChild(); child; child = child->nextSibling()) {
    InsertCopy(xmlDocument, to, *child, Order::SubtreeFirst);
  }
  SVGElement group = document.querySelector("#g").value();
  document.svgElement().appendChild(group);
  EXPECT_THAT(GroupSource(view), Eq(kContent));

  group.remove();
  document.querySelector("#to")->appendChild(group);
  EXPECT_THAT(GroupSource(view), Eq(kContent));
  SVGDocument parsed = ParseSVG(view.sourceText());
  EXPECT_THAT(Describe(document.svgElement()),
              testing::ElementsAreArray(Describe(parsed.svgElement())));
}

TEST(SVGInsertedXmlElement, CanBeRemoved) {
  SVGDocument document = InsertedDocument(R"(<g id="g"><rect id="a"/></g><rect id="b"/>)");
  document.querySelector("#a")->remove();
  const SVGElement removed[] = {document.querySelector("#g").value(),
                                document.querySelector("#b").value()};
  document.removeElements(removed);
  EXPECT_THAT(document.querySelectorAll("#to > *").size(), Eq(0u));
}

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

/// Where an element is before it is inserted into another document.
enum class ForeignElement { InSource, InTree, Removed, New };

/// The parameters are whether the parent is in the source, and where the inserted element is.
class SVGForeignInsertionTest : public testing::TestWithParam<std::tuple<bool, ForeignElement>> {};

TEST_P(SVGForeignInsertionTest, ChangesNeitherDocument) {
  const auto& [parentInSource, place] = GetParam();
  constexpr std::string_view kContent = R"(<g id="g"><rect id="a"/><circle id="b"/></g>)";
  SVGDocument document = parentInSource ? ParseSVG(Source(kContent)) : InsertedDocument(kContent);
  SVGDocument other =
      place == ForeignElement::InTree ? InsertedDocument(kContent) : ParseSVG(Source(kContent));
  SVGElement element =
      place == ForeignElement::New ? SVGElement(SVGLineElement::Create(other)) : Find(other, "#a");
  if (place == ForeignElement::Removed) {
    element.remove();
  }
  const std::optional<SVGElement> elementParent = element.parentElement();
  const std::vector<std::string> elements = Describe(document.svgElement());
  const std::vector<std::string> otherElements = Describe(other.svgElement());

  SVGElement parent = Find(document, "#g");
  const auto isWrongDocumentError = IsDomError(DomErrorType::WrongDocumentError);
  EXPECT_THAT(parent.appendChild(element), isWrongDocumentError);
  EXPECT_THAT(parent.insertBefore(element, Find(document, "#b")), isWrongDocumentError);
  EXPECT_THAT(parent.replaceChild(element, Find(document, "#b")), isWrongDocumentError);

  EXPECT_THAT(element.parentElement(), Eq(elementParent));
  EXPECT_THAT(Describe(document.svgElement()), testing::ElementsAreArray(elements));
  EXPECT_THAT(Describe(other.svgElement()), testing::ElementsAreArray(otherElements));
}

std::string ForeignInsertionName(
    const testing::TestParamInfo<SVGForeignInsertionTest::ParamType>& info) {
  constexpr const char* kPlaces[] = {"ElementInSource", "ElementInTree", "RemovedElement",
                                     "NewElement"};
  return std::string(kPlaces[static_cast<int>(std::get<1>(info.param))]) +
         (std::get<0>(info.param) ? "IntoSource" : "IntoTree");
}

INSTANTIATE_TEST_SUITE_P(All, SVGForeignInsertionTest,
                         testing::Combine(testing::Bool(), testing::Values(ForeignElement::InSource,
                                                                           ForeignElement::InTree,
                                                                           ForeignElement::Removed,
                                                                           ForeignElement::New)),
                         ForeignInsertionName);

TEST(SVGInsertedXmlElement, RefusesAReferenceOfAnotherDocument) {
  constexpr std::string_view kContent = R"(<g id="g"><rect id="a"/></g><circle id="b"/>)";
  SVGDocument document = InsertedDocument(kContent);
  SVGDocument other = InsertedDocument(kContent);
  const std::vector<std::string> elements = Describe(document.svgElement());
  const std::vector<std::string> otherElements = Describe(other.svgElement());

  document.svgElement().insertBefore(Find(document, "#b"), Find(other, "#last"));
  Find(document, "#g").insertBefore(Find(document, "#b"), Find(other, "#a"));
  Find(document, "#g").replaceChild(Find(document, "#b"), Find(other, "#a"));

  EXPECT_THAT(Describe(document.svgElement()), testing::ElementsAreArray(elements));
  EXPECT_THAT(Describe(other.svgElement()), testing::ElementsAreArray(otherElements));
}

TEST(SVGInsertedXmlElement, InsertBeforeAnInsertedElement) {
  source::SourceView view = OpenView(Source(R"(<circle/>)"));
  SVGDocument& document = view.document();
  xml::XMLDocument xmlDocument = document.xmlDocument();
  SVGElement to = document.querySelector("#to").value();
  XmlNode(to).insertBefore(xml::XMLNode::CreateElementNode(xmlDocument, "rect"),
                           XmlNode(document.querySelector("circle").value()));
  XmlNode(to).appendChild(xml::XMLNode::CreateElementNode(xmlDocument, "path"));

  to.insertBefore(SVGLineElement::Create(document), to.firstChild());
  to.insertBefore(SVGEllipseElement::Create(document), to.lastChild());
  EXPECT_THAT(ChildTypes(to), ElementsAre(ElementType::Line, ElementType::Rect, ElementType::Circle,
                                          ElementType::Ellipse, ElementType::Path));
  EXPECT_THAT(std::string(view.sourceText()),
              testing::HasSubstr(R"(<g id="to"><line/><rect/><circle/><ellipse/><path/></g>)"));
}

TEST(SVGInsertedXmlElement, InvalidAttributeKeepsTheOrder) {
  SVGDocument document = ParseSVG(Source(R"(<circle/>)"));
  xml::XMLDocument xmlDocument = document.xmlDocument();
  SVGElement to = document.querySelector("#to").value();
  XmlNode(to).insertBefore(xml::XMLNode::CreateElementNode(xmlDocument, "path"),
                           XmlNode(document.querySelector("circle").value()));
  for (const std::string_view name : {"rect", "line"}) {
    xml::XMLNode node = xml::XMLNode::CreateElementNode(xmlDocument, name);
    node.setAttribute("fill", "no color");
    XmlNode(to).appendChild(node);
  }

  to.insertBefore(document.querySelector("rect").value(), document.querySelector("path"));
  EXPECT_THAT(ChildTypes(to), ElementsAre(ElementType::Rect, ElementType::Path, ElementType::Circle,
                                          ElementType::Line));

  to.replaceChild(document.querySelector("line").value(), document.querySelector("circle").value());
  EXPECT_THAT(ChildTypes(to), ElementsAre(ElementType::Rect, ElementType::Path, ElementType::Line));
}

TEST(SVGInsertedXmlElement, InsertionWithoutEffect) {
  SVGDocument document = ParseSVG(Source(R"(<rect id="r"/><circle id="c"/>)"));
  SVGElement to = document.querySelector("#to").value();
  const SVGElement rect = document.querySelector("#r").value();

  to.insertBefore(rect, rect);
  to.replaceChild(rect, rect);

  xml::XMLDocument xmlDocument = document.xmlDocument();
  xml::XMLNode wrapper = xml::XMLNode::CreateElementNode(xmlDocument, "wrapper");
  XmlNode(document.svgElement()).appendChild(wrapper);
  wrapper.appendChild(XmlNode(to));
  for (const SVGElement& ancestor : {to, document.querySelector("wrapper").value()}) {
    to.replaceChild(ancestor, rect);
    EXPECT_FALSE(document.insertElement(to, ancestor).applied);
  }
  EXPECT_THAT(ChildTypes(to), ElementsAre(ElementType::Rect, ElementType::Circle));

  to.remove();
  to.insertBefore(rect, rect);
  to.replaceChild(rect, rect);
  EXPECT_THAT(ChildTypes(to), ElementsAre(ElementType::Rect, ElementType::Circle));
}

TEST(SVGInsertedXmlElement, DoesNotKeepTheDocumentAlive) {
  std::weak_ptr<DocumentState> state;
  {
    SVGDocument document = InsertedDocument(R"(<rect/>)");
    state = document.handle();
  }
  EXPECT_TRUE(state.expired());
}

TEST(SVGInsertedXmlElement, WorksWithConcurrentDom) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Documents have no locks without threading";
  }
  SVGDocument document = ParseSVG(Source(""));
  document.setThreadingMode(ThreadingMode::ConcurrentDom);
  document.withWriteAccess([&](DocumentWriteAccess&) {
    xml::XMLDocument xmlDocument = document.xmlDocument();
    XmlNode(document.querySelector("#to").value())
        .appendChild(xml::XMLNode::CreateElementNode(xmlDocument, "circle"));
  });
  EXPECT_THAT(document.querySelectorAll("circle").size(), Eq(1u));
}

TEST(SVGInsertedXmlElement, RemovesTreeOnlyChildFromDetachedParentInParsedDocument) {
  SVGDocument document = ParseSVG(Source(""));
  SVGGElement detachedParent = SVGGElement::Create(document);
  SVGRectElement detachedChild = SVGRectElement::Create(document);
  ASSERT_THAT(detachedParent.appendChild(detachedChild), Succeeds());

  const auto removeDetached = detachedParent.removeChild(detachedChild);
  ASSERT_THAT(removeDetached, Succeeds());
  EXPECT_THAT(detachedChild.parentElement(), testing::Eq(std::nullopt));

  SVGElement inSourceParent = document.querySelector("#to").value();
  SVGRectElement inSourceChild = SVGRectElement::Create(document);
  ASSERT_THAT(inSourceParent.appendChild(inSourceChild), Succeeds());

  const auto removeInSource = inSourceParent.removeChild(inSourceChild);
  ASSERT_THAT(removeInSource, Succeeds());
  EXPECT_THAT(inSourceChild.parentElement(), testing::Eq(std::nullopt));
}

TEST(SVGInsertedXmlElement, TextMovedToAnotherElementLeavesTheOldOne) {
  constexpr std::string_view kTo = R"(<text id="to-text" x="2" y="50" font-size="20">)";
  struct Case {
    std::string_view name;
    void (*move)(xml::XMLNode to, xml::XMLNode text);
    std::string_view expected;  ///< Text of the new parent.
  };
  constexpr Case kCases[] = {
      {"insert_before",
       [](xml::XMLNode to, xml::XMLNode text) { to.insertBefore(text, to.firstChild()); }, "ABC"},
      {"replace_child",
       [](xml::XMLNode to, xml::XMLNode text) { to.replaceChild(text, to.firstChild().value()); },
       "AB"},
  };

  for (const Case& testCase : kCases) {
    SCOPED_TRACE(testCase.name);
    SVGDocument document =
        ParseSVG(Source(R"(<text id="from-text" x="2" y="20" font-size="20">AB</text>)" +
                        std::string(kTo) + "C</text>"));
    const auto from = document.querySelector("#from-text")->cast<SVGTextElement>();
    const auto to = document.querySelector("#to-text")->cast<SVGTextElement>();
    (void)Render(document);

    testCase.move(XmlNode(to), XmlNode(from).firstChild().value());

    EXPECT_THAT(from.textContent(), Eq(""));
    EXPECT_THAT(from.getNumberOfChars(), Eq(0));
    EXPECT_THAT(to.textContent(), Eq(testCase.expected));
    SVGDocument parsed =
        ParseSVG(Source(std::string(kTo) + std::string(testCase.expected) + "</text>"));
    CompareBitmapToBitmap(Render(document), Render(parsed),
                          "moved_text_" + std::string(testCase.name), PixelmatchIdentityParams());
  }
}

/// An edit that makes the text of an element longer than the document allows.
struct OverLimitEdit {
  std::string_view name;
  void (*apply)(SVGDocument& document, xml::XMLNode element, std::string_view text);
};

constexpr OverLimitEdit kOverLimitEdits[] = {
    {"set_value", [](SVGDocument&, xml::XMLNode element,
                     std::string_view text) { element.firstChild()->setValue(text); }},
    {"append_child",
     [](SVGDocument& document, xml::XMLNode element, std::string_view text) {
       xml::XMLDocument xmlDocument = document.xmlDocument();
       element.appendChild(xml::XMLNode::CreateDataNode(xmlDocument, text));
     }},
};

TEST(SVGInsertedXmlElement, StyleTextOverTheLimitIsRefused) {
  const std::string other = "<style>#to { opacity: 0.5 }</style>";
  SVGDocument withoutStyle = ParseSVG(Source(other));
  const std::size_t otherBytes = StylesheetBytes(withoutStyle);
  ASSERT_THAT(otherBytes, testing::Gt(0u));
  std::string tooLong;
  for (int i = 0; i < 10; ++i) {
    tooLong += "#last { fill: red }";
  }
  parser::SVGParser::Options options;
  options.maximumParsedPayloadSize = 64 * 1024;

  for (const OverLimitEdit& edit : kOverLimitEdits) {
    SCOPED_TRACE(edit.name);
    ParseWarningSink sink = ParseWarningSink::Disabled();
    SVGDocument document =
        parser::SVGParser::ParseSVG(
            Source(R"(<style id="s">)" + std::string(kGreenRule) + "</style>" + other), sink,
            options)
            .result();
    const SVGElement style = document.querySelector("#s").value();
    ASSERT_THAT(FillOfLast(document), IsColor(css::RGBA(0, 128, 0, 255)));

    edit.apply(document, XmlNode(style), tooLong);
    EXPECT_THAT(RuleCount(style), Eq(0u));
    EXPECT_THAT(StylesheetBytes(document), Eq(otherBytes));
    EXPECT_THAT(FillOfLast(document), IsColor(css::RGBA(0, 0, 0, 255)));

    // A second refused edit has nothing more to give back.
    edit.apply(document, XmlNode(style), tooLong + tooLong);
    EXPECT_THAT(StylesheetBytes(document), Eq(otherBytes));
  }
}

TEST(SVGInsertedXmlElement, TextOverTheLimitIsNotDrawn) {
  const auto textBytes = [](SVGDocument& document) {
    return document.registry()
        .ctx()
        .get<components::ParsedPayloadResourceBudget>()
        .securityStats()
        .projectedTextBytes;
  };
  parser::SVGParser::Options options;
  options.maximumParsedPayloadSize = 16 * 1024;
  const std::string tooLong(32 * 1024, 'z');

  for (const OverLimitEdit& edit : kOverLimitEdits) {
    SCOPED_TRACE(edit.name);
    ParseWarningSink sink = ParseWarningSink::Disabled();
    SVGDocument document =
        parser::SVGParser::ParseSVG(
            Source(R"(<text id="t" x="2" y="20" font-size="20">One</text>)"), sink, options)
            .result();
    const auto text = document.querySelector("#t")->cast<SVGTextElement>();
    ASSERT_THAT(textBytes(document), testing::Gt(0u));
    (void)Render(document);

    edit.apply(document, XmlNode(text), tooLong);

    EXPECT_THAT(text.getNumberOfChars(), Eq(0));
    EXPECT_THAT(textBytes(document), Eq(0u));
    SVGDocument withoutText = ParseSVG(Source(""));
    CompareBitmapToBitmap(Render(document), Render(withoutText),
                          "text_over_the_limit_" + std::string(edit.name),
                          PixelmatchIdentityParams());
  }
}

}  // namespace
}  // namespace donner::svg
