#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>

#include "donner/base/ThreadingConfig.h"
#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/svg/AllSVGElements.h"
#include "donner/svg/SVGCircleElement.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/tests/ParserTestUtils.h"

using testing::Eq;
using testing::HasSubstr;
using testing::IsEmpty;
using testing::Ne;
using testing::Optional;

namespace donner::svg {
namespace {

MATCHER_P2(IsElement, type, tagName, "") {
  *result_listener << "with type " << testing::PrintToString(arg.type()) << " and tag name "
                   << arg.tagName().toString();
  return arg.type() == type && arg.tagName().toString() == std::string_view(tagName);
}

TEST(SVGElementCreate, CreatesEveryElementType) {
  SVGDocument document;
  [&]<typename... Types>(entt::type_list<Types...>) {
    (
        [&]<typename ElementT>() {
          SCOPED_TRACE(ElementT::Tag);
          const Expected<SVGElement, DomError> element =
              SVGElement::CreateElement(document, ElementT::Tag);
          const ElementType expected = details::IsExperimentalElement<ElementT>()
                                           ? ElementType::Unknown
                                           : TypeInThisBuild(ElementT::Type);
          ASSERT_THAT(element, HoldsValue(IsElement(expected, ElementT::Tag)));
          EXPECT_THAT(element->parentElement(), Eq(std::nullopt));
          EXPECT_THAT(element->attributes(), IsEmpty());
        }.template operator()<Types>(),
        ...);
  }(AllSVGElements{});
}

TEST(SVGElementCreate, UnknownNames) {
  SVGDocument document;
  for (const char* name : {"unknown", "RECT", "Rect", "lineargradient", "_a-b.c1", "\xC3\xA9"}) {
    SCOPED_TRACE(name);
    EXPECT_THAT(SVGElement::CreateElement(document, name),
                HoldsValue(IsElement(ElementType::Unknown, name)));
  }
}

TEST(SVGElementCreate, KeepsThePrefix) {
  SVGDocument document;
  EXPECT_THAT(SVGElement::CreateElement(document, {"svg", "rect"}),
              HoldsValue(IsElement(ElementType::Rect, "svg:rect")));
}

TEST(SVGElementCreate, RefusesInvalidNames) {
  SVGDocument document;
  // The last two contain invalid UTF-8 and U+FFFF.
  for (const char* name : {"", " ", "a b", " a", "a ", "1a", "-a", "svg:rect", "a/", "a>", "g/><g",
                           "g onload='x'", "!--", "?a", "a\xC3", "a\xEF\xBF\xBF"}) {
    SCOPED_TRACE(name);
    EXPECT_THAT(SVGElement::CreateElement(document, name),
                IsDomError(DomErrorType::InvalidCharacterError));
  }
  EXPECT_THAT(SVGElement::CreateElement(document, "xmlns"),
              IsDomError(DomErrorType::NamespaceError));
  for (const char* prefix : {"xml", "xmlns"}) {
    SCOPED_TRACE(prefix);
    EXPECT_THAT(SVGElement::CreateElement(document, {prefix, "rect"}),
                IsDomError(DomErrorType::NamespaceError));
  }
  for (const char* prefix : {"a b", "1a", "a:b"}) {
    SCOPED_TRACE(prefix);
    EXPECT_THAT(SVGElement::CreateElement(document, {prefix, "rect"}),
                IsDomError(DomErrorType::InvalidCharacterError));
  }
}

TEST(SVGElementCreate, InsertsIntoAParsedDocument) {
  auto document = instantiateSubtree(R"(<g id="target"/>)");
  Expected<SVGElement, DomError> circle = SVGElement::CreateElement(document, "circle");
  ASSERT_THAT(circle, HoldsValue(testing::_));
  circle->setAttribute("r", "4");
  document.querySelector("#target")->appendChild(*circle);

  EXPECT_THAT(document.querySelector("#target > circle"), Optional(Eq(*circle)));
  EXPECT_THAT(circle->cast<SVGCircleElement>().r(), Eq(Lengthd(4)));
  EXPECT_THAT(document.source(), HasSubstr(R"(<circle r="4"/>)"));
}

SVGDocument ParseDocument(std::string_view source, const parser::SVGParser::Options& options = {}) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto result = parser::SVGParser::ParseSVG(source, warnings, options);
  EXPECT_THAT(result, NoParseError());
  return std::move(result).result();
}

SVGElement ElementById(const SVGDocument& document, std::string_view id) {
  return document.getElementById(id).value();
}

/// A place in a document, `#to`, and what the document has there after `<g><rect width="5"/></g>`
/// was created and inserted.
struct InsertedNamesCase {
  std::string_view name;
  std::string_view source;
  std::string_view expected;
  std::string_view rectName;
};

void PrintTo(const InsertedNamesCase& testCase, std::ostream* os) {
  *os << testCase.name;
}

class InsertedNamesTests : public testing::TestWithParam<InsertedNamesCase> {};

INSTANTIATE_TEST_SUITE_P(
    SVGElementCreate, InsertedNamesTests,
    testing::Values(
        InsertedNamesCase{"DefaultNamespace",
                          R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="to"/></svg>)",
                          R"(<g id="to"><g><rect width="5"/></g></g>)", "rect"},
        InsertedNamesCase{"PrefixOfTheRoot",
                          R"(<s:svg xmlns:s="http://www.w3.org/2000/svg"><s:g id="to"/></s:svg>)",
                          R"(<s:g id="to"><s:g><s:rect width="5"/></s:g></s:g>)", "s:rect"},
        InsertedNamesCase{"ForeignDefaultNamespace",
                          R"(<s:svg xmlns:s="http://www.w3.org/2000/svg" xmlns="urn:d">)"
                          R"(<s:g id="to"/></s:svg>)",
                          R"(<s:g id="to"><s:g><s:rect width="5"/></s:g></s:g>)", "s:rect"},
        InsertedNamesCase{"PrefixOfTheParentBeforeOthers",
                          R"(<s:svg xmlns:a="http://www.w3.org/2000/svg" )"
                          R"(xmlns:s="http://www.w3.org/2000/svg"><s:g id="to"/></s:svg>)",
                          R"(<s:g id="to"><s:g><s:rect width="5"/></s:g></s:g>)", "s:rect"},
        InsertedNamesCase{"PrefixOfAnAncestorInAForeignParent",
                          R"(<s:svg xmlns:s="http://www.w3.org/2000/svg"><s:metadata>)"
                          R"(<m id="to" xmlns="urn:m"/></s:metadata></s:svg>)",
                          R"(<m id="to" xmlns="urn:m"><s:g><s:rect width="5"/></s:g></m>)",
                          "s:rect"},
        InsertedNamesCase{"ReboundPrefix",
                          R"(<s:svg xmlns:s="http://www.w3.org/2000/svg" )"
                          R"(xmlns:t="http://www.w3.org/2000/svg"><s:metadata>)"
                          R"(<m id="to" xmlns="urn:m" xmlns:s="urn:n"/></s:metadata></s:svg>)",
                          R"(xmlns:s="urn:n"><t:g><t:rect width="5"/></t:g></m>)", "t:rect"},
        InsertedNamesCase{"NoPrefixInScope",
                          R"(<s:svg xmlns:s="http://www.w3.org/2000/svg"><s:metadata>)"
                          R"(<m id="to" xmlns="urn:m" xmlns:s="urn:n"/></s:metadata></s:svg>)",
                          R"(<g xmlns="http://www.w3.org/2000/svg"><rect width="5"/></g></m>)",
                          "rect"}),
    [](const testing::TestParamInfo<InsertedNamesCase>& info) {
      return std::string(info.param.name);
    });

TEST_P(InsertedNamesTests, CreatedElementsStayInTheSvgNamespace) {
  SVGDocument document = ParseDocument(GetParam().source);
  SVGGElement group = SVGGElement::Create(document);
  SVGRectElement rect = SVGRectElement::Create(document);
  rect.setWidth(Lengthd(5));
  ASSERT_THAT(group.appendChild(rect), Succeeds());
  ASSERT_THAT(ElementById(document, "to").appendChild(group), Succeeds());

  EXPECT_THAT(document.source(), HasSubstr(GetParam().expected));
  EXPECT_THAT(group.type(), Eq(ElementType::G));
  EXPECT_THAT(rect, IsElement(ElementType::Rect, GetParam().rectName));
  EXPECT_THAT(rect.width(), Eq(Lengthd(5)));

  SVGDocument reparsed = ParseDocument(document.source());
  EXPECT_THAT(reparsed.querySelector("#to > g > rect"),
              Optional(IsElement(ElementType::Rect, GetParam().rectName)));
}

TEST(SVGElementCreate, InsertedElementDoesNotKeepAnUndeclaredPrefix) {
  SVGDocument document =
      ParseDocument(R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="svg"/>)"
                    R"(<metadata><m id="foreign" xmlns="urn:m"/></metadata></svg>)");
  SVGElement first = SVGElement::CreateElement(document, {"p", "rect"}).value();
  ASSERT_THAT(ElementById(document, "svg").appendChild(first), Succeeds());
  EXPECT_THAT(first, IsElement(ElementType::Rect, "rect"));
  EXPECT_THAT(document.source(), HasSubstr(R"(<g id="svg"><rect/></g>)"));

  SVGElement second = SVGElement::CreateElement(document, {"p", "rect"}).value();
  ASSERT_THAT(ElementById(document, "foreign").appendChild(second), Succeeds());
  EXPECT_THAT(second, IsElement(ElementType::Rect, "rect"));
  EXPECT_THAT(document.source(), HasSubstr(R"(<rect xmlns="http://www.w3.org/2000/svg"/></m>)"));
}

TEST(SVGElementCreate, UnknownElementStaysInTheSvgNamespace) {
  SVGDocument document =
      ParseDocument(R"(<s:svg xmlns:s="http://www.w3.org/2000/svg"><s:g id="to"/></s:svg>)");
  SVGElement element = SVGElement::CreateElement(document, "unknown").value();
  ASSERT_THAT(ElementById(document, "to").appendChild(element), Succeeds());
  EXPECT_THAT(document.source(), HasSubstr(R"(<s:g id="to"><s:unknown/></s:g>)"));
}

TEST(SVGElementCreate, RemovedElementStaysInTheSvgNamespaceAtAnotherPlace) {
  SVGDocument document = ParseDocument(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g xmlns:s="http://www.w3.org/2000/svg">)"
      R"(<s:g id="e"><s:rect/><f:rect xmlns:f="urn:f"/></s:g></g><g id="to"/></svg>)");
  SVGElement element = ElementById(document, "e");
  element.remove();
  ASSERT_THAT(ElementById(document, "to").appendChild(element), Succeeds());

  EXPECT_THAT(element, IsElement(ElementType::G, "g"));
  EXPECT_THAT(element.firstChild(), Optional(IsElement(ElementType::Rect, "rect")));
  EXPECT_THAT(element.lastChild(), Optional(IsElement(ElementType::Unknown, "f:rect")));
  EXPECT_THAT(document.source(),
              HasSubstr(R"(<g id="to"><g id="e"><rect/><f:rect xmlns:f="urn:f"/></g></g>)"));
}

TEST(SVGElementCreate, MovedElementStaysInTheSvgNamespace) {
  SVGDocument document = ParseDocument(
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:s="http://www.w3.org/2000/svg">)"
      R"(<g id="e"><s:rect/><rect/><f:rect xmlns:f="urn:f"/></g>)"
      R"(<metadata><m id="to" xmlns="urn:m" xmlns:s="urn:n"/></metadata></svg>)");
  SVGElement element = ElementById(document, "e");
  const auto expectTypes = [&element]() {
    EXPECT_THAT(element, IsElement(ElementType::G, "g"));
    EXPECT_THAT(element.firstChild(), Optional(IsElement(ElementType::Rect, "s:rect")));
    EXPECT_THAT(element.firstChild()->nextSibling(),
                Optional(IsElement(ElementType::Rect, "rect")));
    EXPECT_THAT(element.lastChild(), Optional(IsElement(ElementType::Unknown, "f:rect")));
  };
  const auto reparsedType = [&document](std::string_view selector) {
    return ParseDocument(document.source()).querySelector(selector)->type();
  };

  ASSERT_THAT(ElementById(document, "to").appendChild(element), Succeeds());
  {
    SCOPED_TRACE("in a foreign parent");
    expectTypes();
  }
  EXPECT_THAT(element.getAttribute("xmlns"), Optional(Eq("http://www.w3.org/2000/svg")));
  EXPECT_THAT(element.getAttribute({"xmlns", "s"}), Optional(Eq("http://www.w3.org/2000/svg")));
  EXPECT_THAT(document.source(),
              HasSubstr(R"(<s:rect/><rect/><f:rect xmlns:f="urn:f"/></g></m></metadata></svg>)"));
  EXPECT_THAT(reparsedType("#to > #e"), Eq(ElementType::G));
  EXPECT_THAT(reparsedType("#e > :first-child"), Eq(ElementType::Rect));

  const std::string inForeignParent(document.source());
  ASSERT_THAT(document.svgElement().appendChild(element), Succeeds());
  {
    SCOPED_TRACE("back in the root");
    expectTypes();
  }
  EXPECT_THAT(document.source().size(), Eq(inForeignParent.size()));
}

TEST(SVGElementCreate, RefusedInsertionKeepsNamesAndDeclarations) {
  constexpr std::string_view kSource =
      R"(<s:svg xmlns:s="http://www.w3.org/2000/svg"><s:g id="svg"/>)"
      R"(<s:metadata><m id="foreign" xmlns="urn:m" xmlns:s="urn:n"/></s:metadata></s:svg>)";
  for (const std::string_view parent : {"svg", "foreign"}) {
    SCOPED_TRACE(parent);
    SVGDocument document = ParseDocument(kSource);
    SVGRectElement rect = SVGRectElement::Create(document);
    ASSERT_THAT(rect.setAttribute("title", "a\x01"), Succeeds());
    EXPECT_THAT(ElementById(document, parent).appendChild(rect),
                IsDomError(DomErrorType::OperationError));
    EXPECT_THAT(rect, IsElement(ElementType::Rect, "rect"));
    EXPECT_THAT(rect.attributes(), testing::SizeIs(1));
    EXPECT_THAT(document.source(), Eq(kSource));
  }
}

/// Check that `#e`, a `<rect>` of \p document, cannot move to `#to`, and that nothing changes.
void ExpectRefusedMove(SVGDocument& document) {
  const std::string source(document.source());
  const SVGElement element = ElementById(document, "e");
  const std::optional<SVGElement> parent = element.parentElement();
  EXPECT_THAT(ElementById(document, "to").appendChild(element),
              IsDomError(DomErrorType::OperationError));
  EXPECT_THAT(element, IsElement(ElementType::Rect, "rect"));
  EXPECT_THAT(element.hasAttribute("xmlns"), testing::IsFalse());
  EXPECT_THAT(element.parentElement(), Eq(parent));
  EXPECT_THAT(document.source(), Eq(source));
}

TEST(SVGElementCreate, RefusedMoveKeepsTheSource) {
  parser::SVGParser::Options options;
  options.maximumTreeDepth = 3;
  for (const std::string_view rect : {R"(<rect id="e"/>)", R"(<rect id="e" />)",
                                      "<rect id=\"e\"\n    />", "<rect id=\"e\"\n  ></rect>"}) {
    SCOPED_TRACE(rect);
    SVGDocument document = ParseDocument(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><metadata><m id="to" xmlns="urn:m"/></metadata>)"
        R"(<g>)" +
            std::string(rect) + "</g></svg>",
        options);
    ExpectRefusedMove(document);
  }
}

TEST(SVGElementCreate, MoveWithoutRoomForTheDeclarationInTheSourceIsRefused) {
  constexpr std::string_view kSource =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g><rect id="e"/></g>)"
      R"(<metadata><m id="to" xmlns="urn:m"></m></metadata></svg>)";
  parser::SVGParser::Options options;
  options.maximumInputSize = kSource.size() + 10;
  SVGDocument document = ParseDocument(kSource, options);
  ExpectRefusedMove(document);
}

/// A document where `#e` uses \p prefixCount SVG prefixes that mean another namespace at `#to`.
/// \p openingTag and \p closingTag are the tags of `#e`.
std::string SourceWithReboundPrefixes(std::size_t prefixCount, std::string_view openingTag,
                                      std::string_view closingTag) {
  std::string root = R"(<svg xmlns="http://www.w3.org/2000/svg")";
  std::string foreign = R"(<metadata><m id="to" xmlns="urn:m")";
  std::string moved(openingTag);
  for (std::size_t i = 0; i < prefixCount; ++i) {
    const std::string prefix = "p" + std::to_string(i);
    root += " xmlns:" + prefix + R"(="http://www.w3.org/2000/svg")";
    foreign += " xmlns:" + prefix + R"(="urn:n")";
    moved += "<" + prefix + ":rect/>";
  }
  moved += closingTag;
  return root + "><g>" + moved + "</g>" + foreign + "/></metadata></svg>";
}

TEST(SVGElementCreate, MoveThatNeedsTooManyDeclarationsIsRefused) {
  // INVARIANT: An element can have 1000 attributes. The declarations alone fit.
  std::string openingTag = R"(<rect id="e")";
  for (int i = 0; i < 600; ++i) {
    openingTag += " a" + std::to_string(i) + R"(="")";
  }
  SVGDocument document = ParseDocument(SourceWithReboundPrefixes(600, openingTag + ">", "</rect>"));
  ExpectRefusedMove(document);
}

TEST(SVGElementCreate, DeclarationsOverThePayloadLimitAreRefused) {
  constexpr std::string_view kSource =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g><rect id="e"/></g>)"
      R"(<metadata><m id="to" xmlns="urn:m"></m></metadata></svg>)";
  const auto retainedBytes = [](const SVGDocument& document) {
    return document.registry()
        .ctx()
        .get<components::ParsedPayloadResourceBudget>()
        .securityStats()
        .retainedBytes;
  };
  parser::SVGParser::Options options;
  options.maximumParsedPayloadSize = retainedBytes(ParseDocument(kSource)) + 1024;
  SVGDocument document = ParseDocument(kSource, options);
  const std::size_t retainedBefore = retainedBytes(document);
  ExpectRefusedMove(document);

  SVGRectElement created = SVGRectElement::Create(document);
  EXPECT_THAT(ElementById(document, "to").appendChild(created),
              IsDomError(DomErrorType::OperationError));
  EXPECT_THAT(created, IsElement(ElementType::Rect, "rect"));
  EXPECT_THAT(created.attributes(), IsEmpty());
  EXPECT_THAT(document.source(), Eq(kSource));
  EXPECT_THAT(retainedBytes(document), Eq(retainedBefore));

  EXPECT_THAT(document.svgElement().appendChild(ElementById(document, "e")), Succeeds());
}

TEST(SVGElementCreate, MoveWithManyPrefixesIsOneRemovalAndOneInsertion) {
  constexpr std::size_t kPrefixes = 100;
  SVGDocument document =
      ParseDocument(SourceWithReboundPrefixes(kPrefixes, R"(<g id="e">)", "</g>"));
  const auto store = document.xmlDocument().sharedSourceStore();
  const auto& namespaces = document.registry().ctx().get<xml::components::XMLNamespaceContext>();
  const std::uint64_t anchors = store->resourceStats().liveAnchorCount;
  const std::uint64_t anchorWorkBefore = store->resourceStats().totalAnchorUpdateWork;
  const std::uint64_t scopesBefore = namespaces.scopeResolutionCountForTesting();

  const SVGElement element = ElementById(document, "e");
  const xml::ApplySourceEditResult moved =
      document.insertElement(ElementById(document, "to"), element);
  ASSERT_THAT(moved.applied, testing::IsTrue());

  EXPECT_THAT(moved.sourceDeltas, testing::SizeIs(2)) << "one removal and one insertion";
  EXPECT_THAT(store->resourceStats().totalAnchorUpdateWork - anchorWorkBefore,
              testing::Le(3 * anchors));
  EXPECT_THAT(namespaces.scopeResolutionCountForTesting() - scopesBefore,
              testing::Le(3 * kPrefixes));
  EXPECT_THAT(element.attributes(), testing::SizeIs(kPrefixes + 2));
  EXPECT_THAT(element.firstChild(), Optional(IsElement(ElementType::Rect, "p0:rect")));
  EXPECT_THAT(element.lastChild(), Optional(IsElement(ElementType::Rect, "p99:rect")));
}

TEST(SVGElementCreate, DeclarationDoesNotChangeTheNamespaceOfForeignChildren) {
  SVGDocument document = ParseDocument(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><metadata><m id="to" xmlns="urn:m"/>)"
      R"(<n xmlns=""><rect id="foreign"/></n></metadata></svg>)");
  SVGElement foreign = ElementById(document, "foreign");
  foreign.remove();
  SVGGElement group = SVGGElement::Create(document);
  SVGRectElement rect = SVGRectElement::Create(document);
  ASSERT_THAT(group.appendChild(foreign), Succeeds());
  ASSERT_THAT(foreign.appendChild(rect), Succeeds());
  ASSERT_THAT(ElementById(document, "to").appendChild(group), Succeeds());

  EXPECT_THAT(group.type(), Eq(ElementType::G));
  EXPECT_THAT(foreign, IsElement(ElementType::Unknown, "rect"));
  EXPECT_THAT(rect, IsElement(ElementType::Rect, "rect"));
  EXPECT_THAT(document.source(),
              HasSubstr(R"(<g xmlns="http://www.w3.org/2000/svg"><rect id="foreign" xmlns="">)"
                        R"(<rect xmlns="http://www.w3.org/2000/svg"/></rect></g></m>)"));
}

TEST(SVGElementCreate, DefaultNamespaceOfTheNewParentDoesNotCaptureForeignElements) {
  SVGDocument document =
      ParseDocument(R"(<svg xmlns="http://www.w3.org/2000/svg"><n xmlns=""><rect id="nested"/>)"
                    R"(<rect id="root"/></n></svg>)");
  SVGElement nested = ElementById(document, "nested");
  SVGElement root = ElementById(document, "root");
  nested.remove();
  root.remove();
  SVGGElement group = SVGGElement::Create(document);
  ASSERT_THAT(group.appendChild(nested), Succeeds());
  ASSERT_THAT(document.svgElement().appendChild(group), Succeeds());
  ASSERT_THAT(document.svgElement().appendChild(root), Succeeds());

  EXPECT_THAT(group, IsElement(ElementType::G, "g"));
  EXPECT_THAT(nested, IsElement(ElementType::Unknown, "rect"));
  EXPECT_THAT(root, IsElement(ElementType::Unknown, "rect"));
  EXPECT_THAT(document.source(), HasSubstr(R"(<g><rect id="nested" xmlns=""/></g>)"));
  EXPECT_THAT(document.source(), HasSubstr(R"(<rect id="root" xmlns=""/>)"));
}

TEST(SVGElementCreate, RemovedElementWithItsOwnDefaultNamespaceKeepsItsPrefix) {
  SVGDocument document = ParseDocument(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><metadata><m id="to" xmlns="urn:m"/></metadata>)"
      R"(<g xmlns:p="http://www.w3.org/2000/svg"><p:rect id="e" xmlns="urn:d"><p:title/><d/>)"
      R"(</p:rect></g></svg>)");
  SVGElement element = ElementById(document, "e");
  element.remove();
  ASSERT_THAT(ElementById(document, "to").appendChild(element), Succeeds());

  EXPECT_THAT(element, IsElement(ElementType::Rect, "p:rect"));
  EXPECT_THAT(element.getAttribute("xmlns"), Optional(Eq("urn:d")));
  EXPECT_THAT(element.getAttribute({"xmlns", "p"}), Optional(Eq("http://www.w3.org/2000/svg")));
  EXPECT_THAT(element.firstChild(), Optional(IsElement(ElementType::Title, "title")));
  EXPECT_THAT(element.lastChild(), Optional(IsElement(ElementType::Unknown, "d")));
}

TEST(SVGElementCreate, WorksWithConcurrentDom) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Documents have no locks without threading";
  }
  SVGDocument document;
  document.setThreadingMode(ThreadingMode::ConcurrentDom);
  const Expected<SVGElement, DomError> element = SVGElement::CreateElement(document, "rect");
  ASSERT_THAT(element, HoldsValue(testing::_));
  EXPECT_TRUE(element->isKnownType());
}

}  // namespace
}  // namespace donner::svg
