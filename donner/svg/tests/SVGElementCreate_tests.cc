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
#include "donner/svg/source/SourceView.h"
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
          const ElementType expected =
              details::IsExperimentalElement<ElementT>() ? ElementType::Unknown : ElementT::Type;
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
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto parsed = source::SourceView::Open(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="target"/></svg>)", warnings);
  ASSERT_FALSE(parsed.hasError()) << parsed.error().reason;
  source::SourceView view = std::move(parsed).result();
  SVGDocument& document = view.document();
  Expected<SVGElement, DomError> circle = SVGElement::CreateElement(document, "circle");
  ASSERT_THAT(circle, HoldsValue(testing::_));
  circle->setAttribute("r", "4");
  document.querySelector("#target")->appendChild(*circle);

  EXPECT_THAT(document.querySelector("#target > circle"), Optional(Eq(*circle)));
  EXPECT_THAT(circle->cast<SVGCircleElement>().r(), Eq(Lengthd(4)));
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(<circle r="4"/>)"));
}

source::SourceView OpenDocument(std::string_view source,
                                const source::SourceView::Options& options = {}) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto result = source::SourceView::Open(source, warnings, options);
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
  source::SourceView view = OpenDocument(GetParam().source);
  SVGDocument& document = view.document();
  SVGGElement group = SVGGElement::Create(document);
  SVGRectElement rect = SVGRectElement::Create(document);
  rect.setWidth(Lengthd(5));
  ASSERT_THAT(group.appendChild(rect), Succeeds());
  ASSERT_THAT(ElementById(document, "to").appendChild(group), Succeeds());

  EXPECT_THAT(view.sourceText(), HasSubstr(GetParam().expected));
  EXPECT_THAT(group.type(), Eq(ElementType::G));
  EXPECT_THAT(rect, IsElement(ElementType::Rect, GetParam().rectName));
  EXPECT_THAT(rect.width(), Eq(Lengthd(5)));

  source::SourceView reparsed = OpenDocument(view.sourceText());
  EXPECT_THAT(reparsed.document().querySelector("#to > g > rect"),
              Optional(IsElement(ElementType::Rect, GetParam().rectName)));
}

TEST(SVGElementCreate, InsertedElementDoesNotKeepAnUndeclaredPrefix) {
  source::SourceView view =
      OpenDocument(R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="svg"/>)"
                   R"(<metadata><m id="foreign" xmlns="urn:m"/></metadata></svg>)");
  SVGDocument& document = view.document();
  SVGElement first = SVGElement::CreateElement(document, {"p", "rect"}).value();
  ASSERT_THAT(ElementById(document, "svg").appendChild(first), Succeeds());
  EXPECT_THAT(first, IsElement(ElementType::Rect, "rect"));
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(<g id="svg"><rect/></g>)"));

  SVGElement second = SVGElement::CreateElement(document, {"p", "rect"}).value();
  ASSERT_THAT(ElementById(document, "foreign").appendChild(second), Succeeds());
  EXPECT_THAT(second, IsElement(ElementType::Rect, "rect"));
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(<rect xmlns="http://www.w3.org/2000/svg"/></m>)"));
}

TEST(SVGElementCreate, UnknownElementStaysInTheSvgNamespace) {
  source::SourceView view =
      OpenDocument(R"(<s:svg xmlns:s="http://www.w3.org/2000/svg"><s:g id="to"/></s:svg>)");
  SVGDocument& document = view.document();
  SVGElement element = SVGElement::CreateElement(document, "unknown").value();
  ASSERT_THAT(ElementById(document, "to").appendChild(element), Succeeds());
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(<s:g id="to"><s:unknown/></s:g>)"));
}

TEST(SVGElementCreate, RemovedElementStaysInTheSvgNamespaceAtAnotherPlace) {
  source::SourceView view = OpenDocument(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g xmlns:s="http://www.w3.org/2000/svg">)"
      R"(<s:g id="e"><s:rect/><f:rect xmlns:f="urn:f"/></s:g></g><g id="to"/></svg>)");
  SVGDocument& document = view.document();
  SVGElement element = ElementById(document, "e");
  element.remove();
  ASSERT_THAT(ElementById(document, "to").appendChild(element), Succeeds());

  EXPECT_THAT(element, IsElement(ElementType::G, "g"));
  EXPECT_THAT(element.firstChild(), Optional(IsElement(ElementType::Rect, "rect")));
  EXPECT_THAT(element.lastChild(), Optional(IsElement(ElementType::Unknown, "f:rect")));
  EXPECT_THAT(view.sourceText(),
              HasSubstr(R"(<g id="to"><g id="e"><rect/><f:rect xmlns:f="urn:f"/></g></g>)"));
}

TEST(SVGElementCreate, MovedElementStaysInTheSvgNamespace) {
  source::SourceView view = OpenDocument(
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:s="http://www.w3.org/2000/svg">)"
      R"(<g id="e"><s:rect/><rect/><f:rect xmlns:f="urn:f"/></g>)"
      R"(<metadata><m id="to" xmlns="urn:m" xmlns:s="urn:n"/></metadata></svg>)");
  SVGDocument& document = view.document();
  SVGElement element = ElementById(document, "e");
  const auto expectTypes = [&element]() {
    EXPECT_THAT(element, IsElement(ElementType::G, "g"));
    EXPECT_THAT(element.firstChild(), Optional(IsElement(ElementType::Rect, "s:rect")));
    EXPECT_THAT(element.firstChild()->nextSibling(),
                Optional(IsElement(ElementType::Rect, "rect")));
    EXPECT_THAT(element.lastChild(), Optional(IsElement(ElementType::Unknown, "f:rect")));
  };
  const auto reparsedType = [&view](std::string_view selector) {
    return OpenDocument(view.sourceText()).document().querySelector(selector)->type();
  };

  ASSERT_THAT(ElementById(document, "to").appendChild(element), Succeeds());
  {
    SCOPED_TRACE("in a foreign parent");
    expectTypes();
  }
  EXPECT_THAT(element.getAttribute("xmlns"), Optional(Eq("http://www.w3.org/2000/svg")));
  EXPECT_THAT(element.getAttribute({"xmlns", "s"}), Optional(Eq("http://www.w3.org/2000/svg")));
  EXPECT_THAT(view.sourceText(),
              HasSubstr(R"(<s:rect/><rect/><f:rect xmlns:f="urn:f"/></g></m></metadata></svg>)"));
  EXPECT_THAT(reparsedType("#to > #e"), Eq(ElementType::G));
  EXPECT_THAT(reparsedType("#e > :first-child"), Eq(ElementType::Rect));

  const std::string inForeignParent(view.sourceText());
  ASSERT_THAT(document.svgElement().appendChild(element), Succeeds());
  {
    SCOPED_TRACE("back in the root");
    expectTypes();
  }
  EXPECT_THAT(view.sourceText().size(), Eq(inForeignParent.size()));
}

TEST(SVGElementCreate, MovedElementKeepsItsFormatting) {
  source::SourceView view = OpenDocument(
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:s="http://www.w3.org/2000/svg">)"
      R"(<g  id='e' ><s:rect  width='5'/></g><g id="to" xmlns:s="urn:n"/></svg>)");
  SVGDocument& document = view.document();
  ASSERT_THAT(ElementById(document, "to").appendChild(ElementById(document, "e")), Succeeds());
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(<g  id='e' xmlns:s="http://www.w3.org/2000/svg">)"
                                           R"(<s:rect  width='5'/></g></g></svg>)"));
  EXPECT_THAT(view.verifyLengthSumsForTesting(), testing::IsTrue());
}

TEST(SVGElementCreate, RemovedElementDoesNotCaptureItsForeignChildren) {
  source::SourceView view =
      OpenDocument(R"(<s:svg xmlns:s="http://www.w3.org/2000/svg"><s:g id="e"><data/></s:g>)"
                   R"(<s:g id="to" xmlns="http://www.w3.org/2000/svg"/></s:svg>)");
  SVGDocument& document = view.document();
  SVGElement element = ElementById(document, "e");
  element.remove();
  ASSERT_THAT(ElementById(document, "to").appendChild(element), Succeeds());
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(<s:g id="e"><data xmlns=""/></s:g></s:g>)"));
  EXPECT_THAT(element.firstChild()->getAttribute("xmlns"), Optional(Eq("")));
}

TEST(SVGElementCreate, ReplacementGetsThePrefixOfTheParent) {
  source::SourceView view =
      OpenDocument(R"(<s:svg xmlns:s="http://www.w3.org/2000/svg"><s:g id="to">)"
                   R"(<s:text id="e"/></s:g></s:svg>)");
  SVGDocument& document = view.document();
  const SVGPathElement path = SVGPathElement::Create(document);
  const source::SourceView::ElementReplacement replacements[] = {
      {.parent = ElementById(document, "to"),
       .original = ElementById(document, "e"),
       .replacement = path},
  };
  ASSERT_THAT(view.replaceElements(replacements), Succeeds());
  EXPECT_THAT(path, IsElement(ElementType::Path, "s:path"));
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(<s:g id="to"><s:path/></s:g>)"));
}

TEST(SVGElementCreate, RefusedInsertionKeepsNamesAndDeclarations) {
  constexpr std::string_view kSource =
      R"(<s:svg xmlns:s="http://www.w3.org/2000/svg"><s:g id="svg"/>)"
      R"(<s:metadata><m id="foreign" xmlns="urn:m" xmlns:s="urn:n"/></s:metadata></s:svg>)";
  for (const std::string_view parent : {"svg", "foreign"}) {
    SCOPED_TRACE(parent);
    source::SourceView view = OpenDocument(kSource);
    SVGDocument& document = view.document();
    SVGRectElement rect = SVGRectElement::Create(document);
    ASSERT_THAT(rect.setAttribute("title", "a\x01"), Succeeds());
    EXPECT_THAT(ElementById(document, parent).appendChild(rect),
                IsDomError(DomErrorType::OperationError));
    EXPECT_THAT(rect, IsElement(ElementType::Rect, "rect"));
    EXPECT_THAT(rect.attributes(), testing::SizeIs(1));
    EXPECT_THAT(view.sourceText(), Eq(kSource));
  }
}

/// Check that `#e`, a `<rect>` in \p view, cannot move to `#to`, and that nothing changes.
void ExpectRefusedMove(source::SourceView& view) {
  SVGDocument& document = view.document();
  const std::string source(view.sourceText());
  const SVGElement element = ElementById(document, "e");
  const std::optional<SVGElement> parent = element.parentElement();
  EXPECT_THAT(ElementById(document, "to").appendChild(element),
              IsDomError(DomErrorType::OperationError));
  EXPECT_THAT(element, IsElement(ElementType::Rect, "rect"));
  EXPECT_THAT(element.hasAttribute("xmlns"), testing::IsFalse());
  EXPECT_THAT(element.parentElement(), Eq(parent));
  EXPECT_THAT(view.sourceText(), Eq(source));
}

TEST(SVGElementCreate, RefusedMoveKeepsTheSource) {
  source::SourceView::Options options;
  options.parseOptions.maximumTreeDepth = 3;
  for (const std::string_view rect : {R"(<rect id="e"/>)", R"(<rect id="e" />)",
                                      "<rect id=\"e\"\n    />", "<rect id=\"e\"\n  ></rect>"}) {
    SCOPED_TRACE(rect);
    source::SourceView view = OpenDocument(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><metadata><m id="to" xmlns="urn:m"/></metadata>)"
        R"(<g>)" +
            std::string(rect) + "</g></svg>",
        options);
    ExpectRefusedMove(view);
  }
}

TEST(SVGElementCreate, MoveWithoutRoomForTheDeclarationInTheSourceIsRefused) {
  constexpr std::string_view kSource =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><g><rect id="e"/></g>)"
      R"(<metadata><m id="to" xmlns="urn:m"></m></metadata></svg>)";
  source::SourceView::Options options;
  options.maximumSourceSize = kSource.size() + 10;
  source::SourceView view = OpenDocument(kSource, options);
  ExpectRefusedMove(view);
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
  return root + "><g>" + moved + "</g>" + foreign + "></m></metadata></svg>";
}

TEST(SVGElementCreate, MoveThatNeedsTooManyDeclarationsIsRefused) {
  // INVARIANT: An element can have 1000 attributes. The declarations alone fit.
  std::string openingTag = R"(<rect id="e")";
  for (int i = 0; i < 600; ++i) {
    openingTag += " a" + std::to_string(i) + R"(="")";
  }
  source::SourceView view =
      OpenDocument(SourceWithReboundPrefixes(600, openingTag + ">", "</rect>"));
  ExpectRefusedMove(view);
}

TEST(SVGElementCreate, RefusedMoveWithoutASourceViewKeepsTheTree) {
  std::string openingTag = R"(<rect id="e")";
  for (int i = 0; i < 600; ++i) {
    openingTag += " a" + std::to_string(i) + R"(="")";
  }
  std::optional<source::SourceView> view =
      OpenDocument(SourceWithReboundPrefixes(600, openingTag + ">", "</rect>"));
  SVGDocument document = view->document();
  view.reset();

  const SVGElement element = ElementById(document, "e");
  const std::optional<SVGElement> parent = element.parentElement();
  EXPECT_THAT(ElementById(document, "to").appendChild(element),
              IsDomError(DomErrorType::OperationError));
  EXPECT_THAT(element.parentElement(), Eq(parent));
  EXPECT_THAT(element.attributes(), testing::SizeIs(601));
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
  source::SourceView::Options options;
  options.parseOptions.maximumParsedPayloadSize =
      retainedBytes(OpenDocument(kSource).document()) + 1024;
  source::SourceView view = OpenDocument(kSource, options);
  SVGDocument& document = view.document();
  const std::size_t retainedBefore = retainedBytes(document);
  ExpectRefusedMove(view);

  SVGRectElement created = SVGRectElement::Create(document);
  EXPECT_THAT(ElementById(document, "to").appendChild(created),
              IsDomError(DomErrorType::OperationError));
  EXPECT_THAT(created, IsElement(ElementType::Rect, "rect"));
  EXPECT_THAT(created.attributes(), IsEmpty());
  EXPECT_THAT(view.sourceText(), Eq(kSource));
  EXPECT_THAT(retainedBytes(document), Eq(retainedBefore));

  EXPECT_THAT(document.svgElement().appendChild(ElementById(document, "e")), Succeeds());
}

TEST(SVGElementCreate, MoveWithManyPrefixesIsOneRemovalAndOneInsertion) {
  constexpr std::size_t kPrefixes = 100;
  source::SourceView view =
      OpenDocument(SourceWithReboundPrefixes(kPrefixes, R"(<g id="e">)", "</g>"));
  SVGDocument& document = view.document();
  const auto& namespaces = document.registry().ctx().get<xml::components::XMLNamespaceContext>();
  const std::uint64_t scopesBefore = namespaces.scopeResolutionCountForTesting();

  const SVGElement element = ElementById(document, "e");
  const xml::ApplySourceEditResult moved =
      document.insertElement(ElementById(document, "to"), element);
  ASSERT_THAT(moved.applied, testing::IsTrue());

  EXPECT_THAT(view.takePendingByteDeltas(), testing::SizeIs(2)) << "one removal and one insertion";
  EXPECT_THAT(namespaces.scopeResolutionCountForTesting() - scopesBefore,
              testing::Le(3 * kPrefixes));
  EXPECT_THAT(element.attributes(), testing::SizeIs(kPrefixes + 2));
  EXPECT_THAT(element.firstChild(), Optional(IsElement(ElementType::Rect, "p0:rect")));
  EXPECT_THAT(element.lastChild(), Optional(IsElement(ElementType::Rect, "p99:rect")));
}

TEST(SVGElementCreate, DeclarationDoesNotChangeTheNamespaceOfForeignChildren) {
  source::SourceView view =
      OpenDocument(R"(<svg xmlns="http://www.w3.org/2000/svg"><metadata><m id="to" xmlns="urn:m"/>)"
                   R"(<n xmlns=""><rect id="foreign"/></n></metadata></svg>)");
  SVGDocument& document = view.document();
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
  EXPECT_THAT(view.sourceText(),
              HasSubstr(R"(<g xmlns="http://www.w3.org/2000/svg"><rect id="foreign" xmlns="">)"
                        R"(<rect xmlns="http://www.w3.org/2000/svg"/></rect></g></m>)"));
}

TEST(SVGElementCreate, DefaultNamespaceOfTheNewParentDoesNotCaptureForeignElements) {
  source::SourceView view =
      OpenDocument(R"(<svg xmlns="http://www.w3.org/2000/svg"><n xmlns=""><rect id="nested"/>)"
                   R"(<rect id="root"/></n></svg>)");
  SVGDocument& document = view.document();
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
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(<g><rect id="nested" xmlns=""/></g>)"));
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(<rect id="root" xmlns=""/>)"));
}

TEST(SVGElementCreate, RemovedElementWithItsOwnDefaultNamespaceKeepsItsPrefix) {
  source::SourceView view = OpenDocument(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><metadata><m id="to" xmlns="urn:m"/></metadata>)"
      R"(<g xmlns:p="http://www.w3.org/2000/svg"><p:rect id="e" xmlns="urn:d"><p:title/><d/>)"
      R"(</p:rect></g></svg>)");
  SVGDocument& document = view.document();
  SVGElement element = ElementById(document, "e");
  element.remove();
  ASSERT_THAT(ElementById(document, "to").appendChild(element), Succeeds());

  EXPECT_THAT(element, IsElement(ElementType::Rect, "p:rect"));
  EXPECT_THAT(element.getAttribute("xmlns"), Optional(Eq("urn:d")));
  EXPECT_THAT(element.getAttribute({"xmlns", "p"}), Optional(Eq("http://www.w3.org/2000/svg")));
  EXPECT_THAT(element.firstChild(), Optional(IsElement(ElementType::Title, "title")));
  EXPECT_THAT(element.lastChild(), Optional(IsElement(ElementType::Unknown, "d")));
}

constexpr std::string_view kXlinkUri = "http://www.w3.org/1999/xlink";

xml::XMLQualifiedName XlinkDeclaration() {
  return xml::XMLQualifiedName("xmlns", "xlink");
}

/// An element of a document made by code, which has no namespace declaration, with a `<rect>`.
struct GroupWithRect {
  explicit GroupWithRect(SVGDocument& document)
      : group(SVGGElement::Create(document)), rect(SVGRectElement::Create(document)) {
    EXPECT_THAT(group.appendChild(rect), Succeeds());
  }

  SVGGElement group;
  SVGRectElement rect;
};

TEST(SVGElementNamespace, DeclaringAPrefixKeepsADocumentMadeByCode) {
  SVGDocument document;
  GroupWithRect elements(document);
  SVGSVGElement root = document.svgElement();
  ASSERT_THAT(root.appendChild(elements.group), Succeeds());

  ASSERT_THAT(root.setAttribute(XlinkDeclaration(), kXlinkUri), Succeeds());
  EXPECT_THAT(root, IsElement(ElementType::SVG, "svg"));
  EXPECT_THAT(elements.group, IsElement(ElementType::G, "g"));
  EXPECT_THAT(elements.rect, IsElement(ElementType::Rect, "rect"));

  root.removeAttribute(XlinkDeclaration());
  EXPECT_THAT(root, IsElement(ElementType::SVG, "svg"));
  EXPECT_THAT(elements.rect, IsElement(ElementType::Rect, "rect"));
}

TEST(SVGElementNamespace, RemovingADeclarationThatIsNotThereChangesNothing) {
  SVGDocument document;
  GroupWithRect elements(document);
  SVGSVGElement root = document.svgElement();
  ASSERT_THAT(root.appendChild(elements.group), Succeeds());

  root.removeAttribute("xmlns");
  EXPECT_THAT(root, IsElement(ElementType::SVG, "svg"));
  EXPECT_THAT(elements.rect, IsElement(ElementType::Rect, "rect"));

  ASSERT_THAT(root.setAttribute(XlinkDeclaration(), kXlinkUri), Succeeds());
  xml::XMLNode::TryCast(root.unsafeEntityHandle())->removeAttribute("xmlns");
  EXPECT_THAT(root, IsElement(ElementType::SVG, "svg"));
  EXPECT_THAT(elements.rect, IsElement(ElementType::Rect, "rect"));
}

TEST(SVGElementNamespace, DeclaringAPrefixKeepsAnElementWithoutAParent) {
  for (const bool hasView : {false, true}) {
    SCOPED_TRACE(hasView ? "with a view" : "without a view");
    std::optional<source::SourceView> view;
    if (hasView) {
      view = OpenDocument(R"(<svg xmlns="http://www.w3.org/2000/svg"/>)");
    }
    SVGDocument document = hasView ? view->document() : SVGDocument();
    GroupWithRect elements(document);

    ASSERT_THAT(elements.group.setAttribute({"xmlns", "a"}, "urn:a"), Succeeds());
    EXPECT_THAT(elements.group, IsElement(ElementType::G, "g"));
    EXPECT_THAT(elements.rect, IsElement(ElementType::Rect, "rect"));

    ASSERT_THAT(document.svgElement().appendChild(elements.group), Succeeds());
    EXPECT_THAT(elements.group, IsElement(ElementType::G, "g"));
    EXPECT_THAT(elements.group.getAttribute("xmlns"), Eq(std::nullopt));
    if (hasView) {
      EXPECT_THAT(view->sourceText(), HasSubstr(R"(<g xmlns:a="urn:a"><rect/></g>)"));
    }
  }
}

TEST(SVGElementNamespace, DeclaringAPrefixKeepsARemovedElement) {
  source::SourceView view =
      OpenDocument(R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="e"><rect/></g></svg>)");
  SVGElement group = ElementById(view.document(), "e");
  const SVGElement rect = group.firstChild().value();
  group.remove();

  ASSERT_THAT(group.setAttribute(XlinkDeclaration(), kXlinkUri), Succeeds());
  EXPECT_THAT(group, IsElement(ElementType::G, "g"));
  EXPECT_THAT(rect, IsElement(ElementType::Rect, "rect"));
  group.removeAttribute(XlinkDeclaration());
  EXPECT_THAT(rect, IsElement(ElementType::Rect, "rect"));

  ASSERT_THAT(view.document().svgElement().appendChild(group), Succeeds());
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(<g id="e"><rect/></g>)"));
}

/// Add \p chains times \p chainLength nested `<g>` elements to \p top.
/// @return The innermost one.
SVGElement AppendNestedGroups(SVGDocument& document, const SVGElement& top, int chains,
                              int chainLength) {
  SVGElement innermost = top;
  for (int i = 0; i < chains; ++i) {
    // An insertion visits every ancestor of the parent, so join short chains instead of adding one
    // element at a time to a deep tree, which takes quadratic time.
    const SVGElement chain = SVGGElement::Create(document);
    SVGElement last = chain;
    for (int j = 1; j < chainLength; ++j) {
      const SVGElement child = SVGGElement::Create(document);
      EXPECT_THAT(last.appendChild(child), Succeeds());
      last = child;
    }
    EXPECT_THAT(innermost.appendChild(chain), Succeeds());
    innermost = last;
  }
  return innermost;
}

/// The depth of the tree must not decide whether an edit works, so nothing may use the call stack
/// for each level.
TEST(SVGElementNamespace, DeclaringAPrefixAboveVeryDeepElements) {
  for (const bool isAttached : {true, false}) {
    SCOPED_TRACE(isAttached ? "in the document" : "without a parent");
    SVGDocument document;
    const SVGElement top =
        isAttached ? SVGElement(document.svgElement()) : SVGElement(SVGGElement::Create(document));
    const SVGElement innermost =
        AppendNestedGroups(document, top, /*chains=*/200, /*chainLength=*/100);

    ASSERT_THAT(SVGElement(top).setAttribute(XlinkDeclaration(), kXlinkUri), Succeeds());
    EXPECT_THAT(innermost, IsElement(ElementType::G, "g"));

    ASSERT_THAT(SVGElement(top).setAttribute("xmlns", "urn:other"), Succeeds());
    EXPECT_THAT(innermost, IsElement(ElementType::Unknown, "g"));
  }
}

TEST(SVGElementNamespace, ADeclarationOfTheOwnPrefixChangesTheElement) {
  SVGDocument document;
  GroupWithRect elements(document);
  ASSERT_THAT(document.svgElement().appendChild(elements.group), Succeeds());

  ASSERT_THAT(elements.group.setAttribute("xmlns", "urn:other"), Succeeds());
  EXPECT_THAT(elements.group, IsElement(ElementType::Unknown, "g"));
  EXPECT_THAT(elements.rect, IsElement(ElementType::Unknown, "rect"));
  EXPECT_THAT(document.svgElement(), IsElement(ElementType::SVG, "svg"));

  elements.group.removeAttribute("xmlns");
  EXPECT_THAT(elements.group, IsElement(ElementType::G, "g"));
  EXPECT_THAT(elements.rect, IsElement(ElementType::Rect, "rect"));
}

TEST(SVGElementNamespace, InsertElementKeepsTheNamespaceWithoutADeclaration) {
  SVGDocument document;
  GroupWithRect elements(document);
  ASSERT_THAT(document.insertElement(document.svgElement(), elements.group).applied,
              testing::IsTrue());
  EXPECT_THAT(elements.group, IsElement(ElementType::G, "g"));
  EXPECT_THAT(elements.rect, IsElement(ElementType::Rect, "rect"));

  const SVGGElement parent = SVGGElement::Create(document);
  SVGCircleElement circle = SVGCircleElement::Create(document);
  ASSERT_THAT(document.insertElement(parent, circle).applied, testing::IsTrue());
  EXPECT_THAT(circle, IsElement(ElementType::Circle, "circle"));
}

TEST(SVGElementNamespace, InsertElementKeepsTheNamespaceInAParentWithoutAParent) {
  source::SourceView view =
      OpenDocument(R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="e"/></svg>)");
  SVGDocument& document = view.document();
  const SVGGElement parent = SVGGElement::Create(document);
  GroupWithRect elements(document);
  ASSERT_THAT(document.insertElement(parent, elements.group).applied, testing::IsTrue());
  EXPECT_THAT(elements.group, IsElement(ElementType::G, "g"));
  EXPECT_THAT(elements.rect, IsElement(ElementType::Rect, "rect"));

  ASSERT_THAT(ElementById(document, "e").appendChild(parent), Succeeds());
  EXPECT_THAT(view.sourceText(), HasSubstr(R"(<g id="e"><g><g><rect/></g></g></g>)"));
}

// The namespace of an XML element is known when it is in the document.
TEST(SVGElementNamespace, XmlChildrenOfADetachedElementGetTheirTypesInTheDocument) {
  SVGDocument document = OpenDocument(R"(<svg xmlns="http://www.w3.org/2000/svg"/>)").document();
  SVGGElement parent = SVGGElement::Create(document);
  const SVGGElement group = SVGGElement::Create(document);
  ASSERT_THAT(document.insertElement(parent, group).applied, testing::IsTrue());
  xml::XMLDocument xmlDocument = document.xmlDocument();
  xml::XMLNode groupNode = xml::XMLNode::TryCast(group.unsafeEntityHandle()).value();
  ASSERT_THAT(groupNode.appendChild(xml::XMLNode::CreateElementNode(xmlDocument, "circle")),
              Succeeds());

  ASSERT_THAT(parent.setAttribute(XlinkDeclaration(), kXlinkUri), Succeeds());
  ASSERT_THAT(document.insertElement(document.svgElement(), parent).applied, testing::IsTrue());
  EXPECT_THAT(group.firstChild(), Optional(IsElement(ElementType::Circle, "circle")));
}

TEST(SVGElementNamespace, XmlElementsInADocumentMadeByCodeAreSvgElements) {
  SVGDocument document;
  ASSERT_THAT(document.svgElement().setAttribute(XlinkDeclaration(), kXlinkUri), Succeeds());
  xml::XMLDocument xmlDocument = document.xmlDocument();
  xml::XMLNode root = xml::XMLNode::TryCast(document.svgElement().unsafeEntityHandle()).value();
  ASSERT_THAT(root.appendChild(xml::XMLNode::CreateElementNode(xmlDocument, "rect")), Succeeds());
  ASSERT_THAT(root.appendChild(xml::XMLNode::CreateElementNode(xmlDocument, {"x", "rect"})),
              Succeeds());
  EXPECT_THAT(document.svgElement().firstChild(), Optional(IsElement(ElementType::Rect, "rect")));
  EXPECT_THAT(document.svgElement().lastChild(),
              Optional(IsElement(ElementType::Unknown, "x:rect")));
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
