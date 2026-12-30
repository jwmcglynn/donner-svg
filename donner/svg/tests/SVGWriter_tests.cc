#include "donner/svg/SVGWriter.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLWriter.h"
#include "donner/base/xml/components/AttributesComponent.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/AllSVGElements.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/tests/DocumentParityCheck.h"

namespace donner::svg {
namespace {

using testing::HasSubstr;
using testing::Not;

SVGDocument ParseOrFail(std::string_view source) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto parsed = parser::SVGParser::ParseSVG(source, warnings);
  EXPECT_THAT(parsed, NoParseError());
  return std::move(parsed).result();
}

void ExpectRoundTripParity(std::string_view source) {
  SVGDocument original = ParseOrFail(source);
  original.setCanvasSize(64, 64);

  const auto written = WriteSvg(original);
  ASSERT_THAT(written, HoldsValue(testing::_));

  SVGDocument reparsed = ParseOrFail(written.value());
  reparsed.setCanvasSize(64, 64);

  tests::DocumentParityOptions options;
  options.checkNodePositions = false;
  options.checkRevision = false;
  options.checkPreparedRenderState = false;
  const tests::ParityReport report = tests::CompareDocumentsParity(original, reparsed, 0, options);
  EXPECT_TRUE(report.ok()) << report << "\nwritten: " << written.value();
}

TEST(SVGWriterTests, RoundTripsDiverseSvgDocuments) {
  constexpr std::string_view kSamples[] = {
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><rect id="r" x="4" y="6" width="20" height="30" fill="red"/><circle id="c" cx="40" cy="30" r="10" stroke="blue"/></svg>)",
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><defs><linearGradient id="g"><stop offset="0" stop-color="red"/><stop offset="1" stop-color="blue"/></linearGradient></defs><rect width="40" height="40" fill="url(#g)"/></svg>)svg",
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><defs><filter id="f"><feGaussianBlur stdDeviation="2"/></filter></defs><rect width="20" height="20" filter="url(#f)"/></svg>)svg",
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><style>/* keep */ rect { fill: green; }</style><rect width="12" height="12"/></svg>)",
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><style>rect { fill: green; }<g>rect { fill: red; }</g></style><rect width="12" height="12"/></svg>)",
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><text x="4" y="16">Hello <tspan font-weight="bold">world</tspan><![CDATA[ & !]]></text></svg>)",
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="64" height="64"><defs><rect id="s" width="10" height="10"/></defs><use xlink:href="#s" x="5" y="6"/></svg>)",
  };

  for (const std::string_view sample : kSamples) {
    SCOPED_TRACE(sample);
    ExpectRoundTripParity(sample);
  }
}

TEST(SVGWriterTests, AddsSvgXmlnsForBuiltDocumentsAndRoundTrips) {
  SVGDocument built;
  SVGGElement group = SVGGElement::Create(built);
  ASSERT_THAT(group.setAttribute("id", "layer"), Succeeds());
  SVGRectElement rect = SVGRectElement::Create(built);
  ASSERT_THAT(rect.setAttribute("x", "2"), Succeeds());
  ASSERT_THAT(rect.setAttribute("width", "10"), Succeeds());
  ASSERT_THAT(rect.setAttribute("height", "8"), Succeeds());
  ASSERT_THAT(group.appendChild(rect), Succeeds());
  SVGTextElement text = SVGTextElement::Create(built);
  ASSERT_THAT(text.setTextContent("hi & bye"), Succeeds());
  ASSERT_THAT(group.appendChild(text), Succeeds());
  ASSERT_THAT(built.svgElement().appendChild(group), Succeeds());

  const auto written = WriteSvg(built);
  ASSERT_THAT(written, HoldsValue(testing::_));
  EXPECT_THAT(written.value(), HasSubstr(R"(xmlns="http://www.w3.org/2000/svg")"));

  SVGDocument reparsed = ParseOrFail(written.value());
  ASSERT_THAT(reparsed.querySelector("#layer"), testing::Ne(std::nullopt)) << written.value();
  ASSERT_THAT(reparsed.querySelector("text"), testing::Ne(std::nullopt)) << written.value();
  EXPECT_EQ(reparsed.querySelector("text")->textContent(), "hi & bye");
}

TEST(SVGWriterTests, OmitsUseShadowTrees) {
  constexpr std::string_view kSource =
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="32" height="32">)"
      R"(<defs><rect id="tile" width="10" height="10" fill="red"/></defs>)"
      R"(<use id="u" href="#tile" x="4" y="4"/></svg>)";
  SVGDocument document = ParseOrFail(kSource);
  document.setCanvasSize(32, 32);
  (void)document.querySelector("#u")->cast<SVGGraphicsElement>().getBBox();

  const auto written = WriteSvg(document);
  ASSERT_THAT(written, HoldsValue(testing::_));
  EXPECT_THAT(written.value(), HasSubstr("<use "));
  EXPECT_THAT(written.value(), Not(HasSubstr("use><rect")));
}

TEST(SVGWriterTests, RefusesUnrepresentableTextContent) {
  SVGDocument document;
  SVGTextElement text = SVGTextElement::Create(document);
  ASSERT_THAT(text.setTextContent("bad\x01text"), Succeeds());
  ASSERT_THAT(document.svgElement().appendChild(text), Succeeds());

  const auto written = WriteSvg(document);
  ASSERT_THAT(written, testing::Not(HoldsValue(testing::_)));
  EXPECT_EQ(written.error().type, xml::WriteErrorType::InvalidCharacter);
}

TEST(SVGWriterTests, RefusesInvalidElementNames) {
  SVGDocument document = ParseOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg"/>)");
  xml::XMLDocument xmlDoc = document.xmlDocument();
  xml::XMLNode bad = xml::XMLNode::CreateElementNode(xmlDoc, "1invalid");
  const EntityHandle root = document.svgElement().entityHandle();
  root.get<donner::components::TreeComponent>().appendChild(*root.registry(),
                                                            bad.entityHandle().entity());

  const auto written = WriteSvg(document);
  ASSERT_THAT(written, testing::Not(HoldsValue(testing::_)));
  EXPECT_EQ(written.error().type, xml::WriteErrorType::InvalidName);
}

TEST(SVGWriterTests, DoesNotDuplicateExistingXmlnsAndEscapesCarriageReturn) {
  SVGDocument document =
      ParseOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg"><text>a</text></svg>)");
  ASSERT_THAT(document.querySelector("text")->setTextContent("a\rb"), Succeeds());
  const auto written = WriteSvg(document);
  ASSERT_THAT(written, HoldsValue(testing::_));
  const std::size_t first = written.value().find("xmlns=");
  ASSERT_NE(first, std::string::npos);
  EXPECT_EQ(written.value().find("xmlns=", first + 1), std::string::npos);
  EXPECT_THAT(written.value(), HasSubstr("a&#13;b"));
}

TEST(SVGWriterTests, AcceptsLexicalQualifiedAttributeNamesAndRefusesMalformedOnes) {
  SVGDocument built;
  ASSERT_THAT(built.svgElement().setAttribute("xml:space", "preserve"), Succeeds());

  const auto written = WriteSvg(built);
  ASSERT_THAT(written, HoldsValue(testing::_));
  EXPECT_THAT(written.value(), HasSubstr(R"(xml:space="preserve")"));

  for (const std::string_view badName : {"a:b:c", ":bad", "bad:"}) {
    SCOPED_TRACE(badName);
    SVGDocument document = ParseOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg"/>)");
    const EntityHandle root = document.svgElement().entityHandle();
    root.get<donner::components::AttributesComponent>().setAttribute(
        *root.registry(), xml::XMLQualifiedNameRef(badName), RcString("v"));

    const auto badWritten = WriteSvg(document);
    ASSERT_THAT(badWritten, testing::Not(HoldsValue(testing::_)));
    EXPECT_EQ(badWritten.error().type, xml::WriteErrorType::InvalidName);
  }
}

std::vector<std::string> AttachedPrologXmlStylesheets(const SVGDocument& document) {
  std::vector<std::string> instructions;
  const xml::XMLDocument xmlDoc = document.xmlDocument();
  for (std::optional<xml::XMLNode> node = xmlDoc.root().firstChild(); node.has_value();
       node = node->nextSibling()) {
    if (node->type() == xml::XMLNode::Type::Element) {
      break;
    }
    if (node->type() == xml::XMLNode::Type::ProcessingInstruction &&
        node->tagName().name == "xml-stylesheet") {
      instructions.emplace_back(node->value().value_or(RcString()).str());
    }
  }
  return instructions;
}

TEST(SVGWriterTests, PreservesAttachedPrologXmlStylesheetInstructionsInOrder) {
  constexpr std::string_view kSingle = R"(<?xml-stylesheet type="text/css" href="a.css"?>)"
                                       R"(<svg xmlns="http://www.w3.org/2000/svg"><rect/></svg>)";
  const SVGDocument singleDoc = ParseOrFail(kSingle);
  const auto singleWritten = WriteSvg(singleDoc);
  ASSERT_THAT(singleWritten, HoldsValue(testing::_));
  EXPECT_EQ(singleWritten.value(), kSingle);

  constexpr std::string_view kTwo =
      R"(<?xml-stylesheet type="text/css" href="a.css"?>)"
      R"(<?xml-stylesheet type="text/css" media="screen" href="b.css"?>)"
      R"(<svg xmlns="http://www.w3.org/2000/svg"><rect/></svg>)";
  const SVGDocument twoDoc = ParseOrFail(kTwo);
  const auto twoWritten = WriteSvg(twoDoc);
  ASSERT_THAT(twoWritten, HoldsValue(testing::_));
  EXPECT_EQ(twoWritten.value(), kTwo);

  const SVGDocument reparsed = ParseOrFail(twoWritten.value());
  EXPECT_EQ(AttachedPrologXmlStylesheets(reparsed), AttachedPrologXmlStylesheets(twoDoc));
}

TEST(SVGWriterTests, WritesCommentsAndInstructionsNextToTheRoot) {
  constexpr std::string_view kRoot = R"(<svg xmlns="http://www.w3.org/2000/svg"><rect/></svg>)";
  SVGDocument document = ParseOrFail(kRoot);
  xml::XMLDocument tree = document.xmlDocument();
  xml::XMLNode top = tree.root();
  const std::optional<xml::XMLNode> root = top.firstChild();
  ASSERT_THAT(top.insertBefore(xml::XMLNode::CreateDocTypeNode(tree, "svg"), root), Succeeds());
  ASSERT_THAT(top.insertBefore(xml::XMLNode::CreateCommentNode(tree, "a"), root), Succeeds());
  ASSERT_THAT(
      top.insertBefore(xml::XMLNode::CreateProcessingInstructionNode(tree, "foo", "a"), root),
      Succeeds());
  ASSERT_THAT(top.appendChild(xml::XMLNode::CreateProcessingInstructionNode(tree, "foo", "b")),
              Succeeds());
  ASSERT_THAT(top.appendChild(xml::XMLNode::CreateCommentNode(tree, "b")), Succeeds());

  EXPECT_THAT(WriteSvg(document), HoldsValue(testing::Eq("<!--a--><?foo a?>" + std::string(kRoot) +
                                                         "<?foo b?><!--b-->")));
}

/// The parser accepts these with a warning, so a document from a file can have them.
TEST(SVGWriterTests, WritesNodesNextToTheRootThatTheParserAccepts) {
  constexpr std::string_view kRoot = R"(<svg xmlns="http://www.w3.org/2000/svg"/>)";
  for (const std::string_view value : {" made by a -- b ", "- title -", "-", "--", ">"}) {
    SCOPED_TRACE(value);
    SVGDocument document = ParseOrFail(kRoot);
    xml::XMLDocument tree = document.xmlDocument();
    ASSERT_THAT(tree.root().appendChild(xml::XMLNode::CreateCommentNode(tree, value)), Succeeds());
    EXPECT_THAT(WriteSvg(document),
                HoldsValue(testing::Eq(std::string(kRoot) + "<!--" + std::string(value) + "-->")));
  }
  SVGDocument document = ParseOrFail(kRoot);
  xml::XMLDocument tree = document.xmlDocument();
  ASSERT_THAT(
      tree.root().appendChild(xml::XMLNode::CreateProcessingInstructionNode(tree, "a:b", "c")),
      Succeeds());
  EXPECT_THAT(WriteSvg(document), HoldsValue(testing::Eq(std::string(kRoot) + "<?a:b c?>")));
}

/// The parser would read other nodes from the text of these.
TEST(SVGWriterTests, RefusesNodesNextToTheRootThatEndEarlier) {
  const auto errorOf = [](const auto& create) {
    SVGDocument document = ParseOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg"/>)");
    xml::XMLDocument tree = document.xmlDocument();
    EXPECT_THAT(tree.root().appendChild(create(tree)), Succeeds());
    const auto written = WriteSvg(document);
    return written.has_value() ? std::nullopt : std::make_optional(written.error().type);
  };
  for (const std::string_view value : {"a-->b", "a--><b/><!--"}) {
    SCOPED_TRACE(value);
    EXPECT_THAT(errorOf([value](xml::XMLDocument& tree) {
                  return xml::XMLNode::CreateCommentNode(tree, value);
                }),
                testing::Optional(xml::WriteErrorType::InvalidComment));
  }
  EXPECT_THAT(errorOf([](xml::XMLDocument& tree) {
                return xml::XMLNode::CreateProcessingInstructionNode(tree, "foo", "a?>b");
              }),
              testing::Optional(xml::WriteErrorType::InvalidProcessingInstruction));
}

/// Describe \p node and its subtree by resolved namespaces, leaving out the declarations.
std::string DescribeResolved(const xml::XMLNode& node) {
  const auto resolve = [&node](const xml::XMLQualifiedNameRef& name) {
    const std::optional<RcString> uri = node.getNamespaceUri(RcString(name.namespacePrefix));
    return "{" + uri.value_or(RcString()).str() + "}" + name.toString();
  };
  if (node.type() != xml::XMLNode::Type::Element) {
    return "[" + node.value().value_or(RcString()).str() + "]";
  }
  std::string result = "<" + resolve(node.tagName());
  for (const xml::XMLQualifiedNameRef& name : node.attributes()) {
    if (name == xml::XMLQualifiedNameRef("xmlns") || name.namespacePrefix == "xmlns") {
      continue;
    }
    result += " " + (name.namespacePrefix.empty() ? name.toString() : resolve(name)) + "=" +
              node.getAttribute(name).value_or(RcString()).str();
  }
  result += ">";
  for (std::optional<xml::XMLNode> child = node.firstChild(); child.has_value();
       child = child->nextSibling()) {
    result += DescribeResolved(*child);
  }
  return result + "</>";
}

std::string DescribeElementE(SVGDocument& document) {
  const std::optional<SVGElement> element = document.querySelector("#e");
  if (!element.has_value()) {
    return "no element #e";
  }
  return DescribeResolved(xml::XMLNode::TryCast(element->entityHandle()).value());
}

struct WriteElementCase {
  std::string_view name;
  std::string_view before;    ///< Document text in front of the element.
  std::string_view element;   ///< Text of the element with the id `e`.
  std::string_view after;     ///< Document text behind the element.
  std::string_view expected;  ///< Text that the writer returns for the element.

  friend std::ostream& operator<<(std::ostream& os, const WriteElementCase& value) {
    return os << value.name;
  }
};

constexpr std::string_view kSvg = R"(<svg xmlns="http://www.w3.org/2000/svg">)";
constexpr std::string_view kSvgXLink =
    R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">)";

constexpr WriteElementCase kWriteElementCases[] = {
    {"DefaultNamespace", kSvg, R"(<g id="e"><rect height="4" width="3"/></g>)", "<rect/></svg>",
     R"(<g xmlns="http://www.w3.org/2000/svg" id="e"><rect height="4" width="3"/></g>)"},
    {"PrefixOnTheElement", kSvgXLink, R"(<use xlink:href="#a" id="e"/>)", R"(<g id="a"/></svg>)",
     R"(<use xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink")"
     R"( xlink:href="#a" id="e"/>)"},
    {"PrefixOnADescendant", kSvgXLink, R"(<g id="e"><g><use xlink:href="#a"/></g></g>)",
     R"(<g id="a"/></svg>)",
     R"(<g xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink")"
     R"( id="e"><g><use xlink:href="#a"/></g></g>)"},
    {"UnusedPrefix", kSvgXLink, R"(<g id="e"/>)", "</svg>",
     R"(<g xmlns="http://www.w3.org/2000/svg" id="e"/>)"},
    {"NearestDeclaration",
     R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:a="urn:far"><g xmlns:a="urn:near">)",
     R"(<g id="e" a:x="1"/>)", "</g></svg>",
     R"(<g xmlns="http://www.w3.org/2000/svg" xmlns:a="urn:near" id="e" a:x="1"/>)"},
    {"OwnDeclarations", R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:a="urn:far">)",
     R"(<g xmlns:a="urn:own" id="e" xmlns="http://www.w3.org/2000/svg" a:x="1"/>)", "</svg>",
     R"(<g xmlns:a="urn:own" id="e" a:x="1" xmlns="http://www.w3.org/2000/svg"/>)"},
    {"DeclarationOnADescendant", kSvg, R"(<g id="e"><g xmlns:a="urn:own" a:x="1"/></g>)", "</svg>",
     R"(<g xmlns="http://www.w3.org/2000/svg" id="e"><g xmlns:a="urn:own" a:x="1"/></g>)"},
    {"PrefixedSvgElements", R"(<s:svg xmlns:s="http://www.w3.org/2000/svg">)",
     R"(<s:g id="e"><s:rect/></s:g>)", "</s:svg>",
     R"(<s:g xmlns:s="http://www.w3.org/2000/svg" id="e"><s:rect/></s:g>)"},
    {"ForeignDefaultNamespace", R"(<s:svg xmlns:s="http://www.w3.org/2000/svg" xmlns="urn:d">)",
     R"(<s:g id="e"><data/></s:g>)", "</s:svg>",
     R"(<s:g xmlns="urn:d" xmlns:s="http://www.w3.org/2000/svg" id="e"><data/></s:g>)"},
    {"NoDefaultNamespace", R"(<s:svg xmlns:s="http://www.w3.org/2000/svg">)",
     R"(<s:g id="e"><data/></s:g>)", "</s:svg>",
     R"(<s:g xmlns="" xmlns:s="http://www.w3.org/2000/svg" id="e"><data/></s:g>)"},
    {"ForeignElement", R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:d="urn:d"><metadata>)",
     R"(<d:work id="e"><d:title>T</d:title></d:work>)", "</metadata></svg>",
     R"(<d:work xmlns:d="urn:d" id="e"><d:title>T</d:title></d:work>)"},
    {"XmlPrefixIsNeverDeclared", kSvg, R"(<text id="e" xml:space="preserve"> a  b </text>)",
     "</svg>",
     R"(<text xmlns="http://www.w3.org/2000/svg" id="e" xml:space="preserve"> a  b </text>)"},
    {"UriNeedsEscapes",
     R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:a="urn:a&amp;&quot;b&quot;">)",
     R"(<g id="e" a:x="1"/>)", "</svg>",
     R"(<g xmlns="http://www.w3.org/2000/svg" xmlns:a="urn:a&amp;&quot;b&quot;" id="e" a:x="1"/>)"},
    {"PrefixWithoutDeclaration", kSvg, R"(<g id="e" u:x="1"/>)", "</svg>",
     R"(<g xmlns="http://www.w3.org/2000/svg" id="e" u:x="1"/>)"},
    {"TextCommentsAndCData", kSvg,
     R"(<text id="e">a &amp; <!--c--><tspan>b</tspan> <![CDATA[<&]]></text>)", "</svg>",
     R"(<text xmlns="http://www.w3.org/2000/svg" id="e">a &amp; <!--c--><tspan>b</tspan>)"
     R"( <![CDATA[<&]]></text>)"},
};

class SVGWriterElementTests : public testing::TestWithParam<WriteElementCase> {};

TEST_P(SVGWriterElementTests, WritesTextThatGivesTheSameElement) {
  const WriteElementCase& param = GetParam();
  const std::string before(param.before);
  const std::string after(param.after);
  SVGDocument original = ParseOrFail(before + std::string(param.element) + after);
  ASSERT_THAT(original.querySelector("#e"), testing::Ne(std::nullopt));

  const auto written = WriteSvg(original.querySelector("#e").value());
  ASSERT_THAT(written, HoldsValue(testing::Eq(param.expected)));

  // A parent that gives the same prefixes another meaning shows that the text needs no context.
  const std::string aloneSource =
      R"(<w:svg xmlns:w="http://www.w3.org/2000/svg" xmlns="urn:w" xmlns:a="urn:w" )"
      R"(xmlns:d="urn:w" xmlns:s="urn:w" xmlns:xlink="urn:w">)" +
      written.value() + "</w:svg>";
  SVGDocument alone = ParseOrFail(aloneSource);
  EXPECT_THAT(DescribeElementE(alone), testing::Eq(DescribeElementE(original)));

  SVGDocument insertedAgain = ParseOrFail(before + written.value() + after);
  original.setCanvasSize(64, 64);
  insertedAgain.setCanvasSize(64, 64);
  tests::DocumentParityOptions options;
  options.checkTree = false;  // The written element has declarations that the original inherits.
  options.checkNodePositions = false;
  options.checkRevision = false;
  options.checkPreparedRenderState = false;
  EXPECT_THAT(tests::CompareDocumentsParity(original, insertedAgain, 0, options).mismatches,
              testing::IsEmpty());
  EXPECT_THAT(DescribeElementE(insertedAgain), testing::Eq(DescribeElementE(original)));
}

INSTANTIATE_TEST_SUITE_P(Elements, SVGWriterElementTests, testing::ValuesIn(kWriteElementCases),
                         [](const testing::TestParamInfo<WriteElementCase>& info) {
                           return std::string(info.param.name);
                         });

TEST(SVGWriterTests, WritesDocumentElementWithoutStylesheetInstructions) {
  constexpr std::string_view kElement = R"(<svg xmlns="http://www.w3.org/2000/svg"><g/></svg>)";
  const SVGDocument document =
      ParseOrFail(R"(<?xml-stylesheet type="text/css" href="a.css"?>)" + std::string(kElement));
  EXPECT_THAT(WriteSvg(document.svgElement()), HoldsValue(testing::Eq(kElement)));
}

TEST(SVGWriterTests, DocumentDeclaresTheNamespaceOfAPrefixedRoot) {
  constexpr std::string_view kSource =
      R"(<s:svg xmlns:s="http://www.w3.org/2000/svg"><s:g/></s:svg>)";
  SVGDocument document = ParseOrFail(kSource);
  document.svgElement().removeAttribute(xml::XMLQualifiedNameRef("xmlns", "s"));
  ASSERT_THAT(document.svgElement().hasAttribute(xml::XMLQualifiedNameRef("xmlns", "s")),
              testing::IsFalse());

  const auto written = WriteSvg(document);
  ASSERT_THAT(written, HoldsValue(testing::Eq(kSource)));
  EXPECT_THAT(ParseOrFail(written.value()).querySelector("g"), testing::Ne(std::nullopt));
  EXPECT_THAT(WriteSvg(document.svgElement()), HoldsValue(testing::Eq("<s:svg><s:g/></s:svg>")));
}

struct InsertedNamespaceCase {
  std::string_view name;
  std::string_view source;    ///< Document with a place `#to`.
  std::string_view expected;  ///< Text of `#to` with a new `<g><rect/></g>` in it.

  friend std::ostream& operator<<(std::ostream& os, const InsertedNamespaceCase& value) {
    return os << value.name;
  }
};

class SVGWriterInsertedNamespaceTests : public testing::TestWithParam<InsertedNamespaceCase> {};

/// Issue #3803: a new SVG element is still one when the written text is parsed.
TEST_P(SVGWriterInsertedNamespaceTests, NewElementsStayInTheSvgNamespace) {
  SVGDocument document = ParseOrFail(GetParam().source);
  SVGGElement group = SVGGElement::Create(document);
  ASSERT_THAT(group.appendChild(SVGRectElement::Create(document)), Succeeds());
  ASSERT_THAT(document.querySelector("#to").value().appendChild(group), Succeeds());

  const auto written = WriteSvg(document);
  ASSERT_THAT(written, HoldsValue(HasSubstr(GetParam().expected)));

  SVGDocument reparsed = ParseOrFail(written.value());
  const std::optional<SVGElement> rect = reparsed.querySelector("#to > g > rect");
  ASSERT_THAT(rect, testing::Ne(std::nullopt)) << written.value();
  EXPECT_THAT(rect->type(), testing::Eq(ElementType::Rect)) << written.value();
  EXPECT_THAT(WriteSvg(reparsed), HoldsValue(testing::Eq(written.value())));
}

INSTANTIATE_TEST_SUITE_P(
    Insertions, SVGWriterInsertedNamespaceTests,
    testing::Values(
        InsertedNamespaceCase{"DefaultNamespace",
                              R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="to"/></svg>)",
                              R"(<g id="to"><g><rect/></g></g>)"},
        InsertedNamespaceCase{
            "PrefixOfTheRoot",
            R"(<s:svg xmlns:s="http://www.w3.org/2000/svg"><s:g id="to"/></s:svg>)",
            R"(<s:g id="to"><s:g><s:rect/></s:g></s:g>)"},
        InsertedNamespaceCase{"PrefixAndForeignDefaultNamespace",
                              R"(<s:svg xmlns:s="http://www.w3.org/2000/svg" xmlns="urn:d">)"
                              R"(<s:g id="to"><data/></s:g></s:svg>)",
                              R"(<s:g id="to"><data/><s:g><s:rect/></s:g></s:g>)"},
        InsertedNamespaceCase{"PrefixAndDefaultNamespace",
                              R"(<s:svg xmlns:s="http://www.w3.org/2000/svg" )"
                              R"(xmlns="http://www.w3.org/2000/svg"><s:g id="to"/></s:svg>)",
                              R"(<s:g id="to"><g><rect/></g></s:g>)"}),
    [](const testing::TestParamInfo<InsertedNamespaceCase>& info) {
      return std::string(info.param.name);
    });

TEST(SVGWriterTests, InsertedForeignElementStaysOutsideOfTheSvgNamespace) {
  SVGDocument document = ParseOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg">)"
                                     R"(<n xmlns=""><rect id="e"/></n><g id="to"/></svg>)");
  const SVGElement element = document.querySelector("#e").value();
  ASSERT_THAT(element.type(), testing::Eq(ElementType::Unknown));
  ASSERT_THAT(document.querySelector("#to").value().appendChild(element), Succeeds());

  const auto written = WriteSvg(document);
  ASSERT_THAT(written, HoldsValue(HasSubstr(R"(<g id="to"><rect xmlns="" id="e"/></g>)")));
  EXPECT_THAT(ParseOrFail(written.value()).querySelector("#e")->type(),
              testing::Eq(ElementType::Unknown));
}

TEST(SVGWriterTests, RootWithoutItsDeclarationKeepsItsChildrenInTheSvgNamespace) {
  constexpr std::string_view kSource =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g><rect/></g></svg>)";
  SVGDocument document = ParseOrFail(kSource);
  document.svgElement().removeAttribute(xml::XMLQualifiedNameRef("xmlns"));
  EXPECT_THAT(WriteSvg(document), HoldsValue(testing::Eq(kSource)));
}

TEST(SVGWriterTests, RemovedElementStaysOutsideOfTheSvgNamespace) {
  struct TestCase {
    std::string_view content;
    std::string_view expected;
  };
  constexpr TestCase kCases[] = {
      {R"(<q xmlns=""><z id="e"/></q>)", R"(<z xmlns="" id="e"/>)"},
      {R"(<q xmlns=""><rect id="e"/></q>)", R"(<rect xmlns="" id="e"/>)"},
      {R"(<q xmlns=""><z id="e"><rect/></z></q>)", R"(<z xmlns="" id="e"><rect/></z>)"},
      {R"(<q xmlns=""><s:g id="e"><rect/><s:g><rect><z/></rect></s:g></s:g></q>)",
       R"(<s:g xmlns="http://www.w3.org/2000/svg" xmlns:s="http://www.w3.org/2000/svg" id="e">)"
       R"(<rect xmlns=""/><s:g><rect xmlns=""><z/></rect></s:g></s:g>)"},
      {R"(<g id="e"><z xmlns="urn:z"><rect/></z><rect/></g>)",
       R"(<g xmlns="http://www.w3.org/2000/svg" id="e"><z xmlns="urn:z"><rect/></z><rect/></g>)"},
      {R"(<g id="e"><s:g xmlns="urn:z"><z/></s:g></g>)",
       R"(<g xmlns="http://www.w3.org/2000/svg" xmlns:s="http://www.w3.org/2000/svg" id="e">)"
       R"(<s:g xmlns="urn:z"><z/></s:g></g>)"},
  };

  for (const TestCase& testCase : kCases) {
    SCOPED_TRACE(testCase.content);
    SVGDocument document = ParseOrFail(
        R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:s="http://www.w3.org/2000/svg">)"
        R"(<metadata>)" +
        std::string(testCase.content) + "</metadata></svg>");
    const std::string before = DescribeElementE(document);
    SVGElement element = document.querySelector("#e").value();
    element.remove();

    const auto written = WriteSvg(element);
    ASSERT_THAT(written, HoldsValue(testing::Eq(testCase.expected)));
    SVGDocument again = ParseOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg"><metadata>)" +
                                    written.value() + "</metadata></svg>");
    EXPECT_THAT(DescribeElementE(again), testing::Eq(before));
  }
}

TEST(SVGWriterTests, CreatedElementInARemovedParentStaysInTheSvgNamespace) {
  SVGDocument document =
      ParseOrFail(R"(<s:svg xmlns:s="http://www.w3.org/2000/svg"><s:g id="e"/></s:svg>)");
  SVGElement parent = document.querySelector("#e").value();
  parent.remove();
  ASSERT_THAT(parent.appendChild(SVGRectElement::Create(document)), Succeeds());
  EXPECT_THAT(WriteSvg(parent),
              HoldsValue(testing::Eq(R"(<s:g xmlns="" xmlns:s="http://www.w3.org/2000/svg" id="e">)"
                                     R"(<rect xmlns="http://www.w3.org/2000/svg"/></s:g>)")));
}

TEST(SVGWriterTests, WritesRemovedElementWithTheNamespacesOfItsDocument) {
  struct TestCase {
    std::string_view source;
    std::string_view expected;
  };
  constexpr TestCase kCases[] = {
      {R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">)"
       R"(<use id="e" xlink:href="#a"/></svg>)",
       R"(<use xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink")"
       R"( xlink:href="#a" id="e"/>)"},
      {R"(<s:svg xmlns:s="http://www.w3.org/2000/svg"><s:g id="e"><s:rect/></s:g></s:svg>)",
       R"(<s:g xmlns:s="http://www.w3.org/2000/svg" id="e"><s:rect/></s:g>)"},
      {R"(<svg xmlns="http://www.w3.org/2000/svg"><g xmlns:s="http://www.w3.org/2000/svg">)"
       R"(<s:rect id="e"/></g></svg>)",
       R"(<s:rect xmlns:s="http://www.w3.org/2000/svg" id="e"/>)"},
  };

  for (const TestCase& testCase : kCases) {
    SCOPED_TRACE(testCase.source);
    SVGDocument document = ParseOrFail(testCase.source);
    SVGElement element = document.querySelector("#e").value();
    element.remove();
    EXPECT_THAT(WriteSvg(element), HoldsValue(testing::Eq(testCase.expected)));
  }
}

TEST(SVGWriterTests, WritesCreatedElementOutsideOfTheTree) {
  for (const std::string_view source :
       {R"(<svg xmlns="http://www.w3.org/2000/svg"/>)",
        R"(<s:svg xmlns:s="http://www.w3.org/2000/svg" xmlns="urn:d"/>)"}) {
    SCOPED_TRACE(source);
    SVGDocument document = ParseOrFail(source);
    SVGGElement group = SVGGElement::Create(document);
    SVGTextElement text = SVGTextElement::Create(document);
    ASSERT_THAT(text.setTextContent("a < b"), Succeeds());
    ASSERT_THAT(group.appendChild(text), Succeeds());

    EXPECT_THAT(WriteSvg(group),
                HoldsValue(testing::Eq(
                    R"(<g xmlns="http://www.w3.org/2000/svg"><text>a &lt; b</text></g>)")));
  }
}

TEST(SVGWriterTests, WrittenElementHasNoGeneratedInstances) {
  SVGDocument document = ParseOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg">)"
                                     R"(<rect id="tile" width="10" height="10"/>)"
                                     R"(<g id="e"><use id="u" href="#tile"/></g></svg>)");
  document.setCanvasSize(32, 32);
  ASSERT_THAT(document.querySelector("#u")->cast<SVGGraphicsElement>().getBBox(),
              testing::Eq(Box2d({0, 0}, {10, 10})));

  EXPECT_THAT(WriteSvg(document.querySelector("#e").value()),
              HoldsValue(testing::Eq(R"(<g xmlns="http://www.w3.org/2000/svg" id="e">)"
                                     R"(<use href="#tile" id="u"/></g>)")));
}

TEST(SVGWriterTests, RefusesElementThatXmlCannotRepresent) {
  SVGDocument document = ParseOrFail(R"(<svg xmlns="http://www.w3.org/2000/svg"/>)");
  SVGTextElement text = SVGTextElement::Create(document);
  ASSERT_THAT(text.setTextContent("bad\x01text"), Succeeds());
  SVGGElement parent = SVGGElement::Create(document);
  ASSERT_THAT(parent.setAttribute(xml::XMLQualifiedNameRef("xmlns", "a"), "u\x01"), Succeeds());
  SVGGElement badNamespace = SVGGElement::Create(document);
  ASSERT_THAT(badNamespace.setAttribute(xml::XMLQualifiedNameRef("a", "x"), "1"), Succeeds());
  ASSERT_THAT(parent.appendChild(badNamespace), Succeeds());

  for (const SVGElement& element : {SVGElement(text), SVGElement(badNamespace)}) {
    const auto written = WriteSvg(element);
    ASSERT_THAT(written, Not(HoldsValue(testing::_)));
    EXPECT_THAT(written.error().type, testing::Eq(xml::WriteErrorType::InvalidCharacter));
  }
}

}  // namespace
}  // namespace donner::svg
