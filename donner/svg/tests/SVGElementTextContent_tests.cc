/// @file
/// Tests for \ref donner::svg::SVGElement::textContent and
/// \ref donner::svg::SVGElement::setTextContent.

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <pthread.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/ThreadingConfig.h"
#include "donner/base/Transform.h"
#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/svg/SVG.h"
#include "donner/svg/SVGAnimateTransformElement.h"
#include "donner/svg/SVGGElement.h"
#include "donner/svg/SVGRectElement.h"
#include "donner/svg/SVGStyleElement.h"
#include "donner/svg/SVGTSpanElement.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/SVGTitleElement.h"
#include "donner/svg/components/SVGDocumentContext.h"
#include "donner/svg/components/text/TextComponent.h"
#include "donner/svg/renderer/RenderingContext.h"
#include "donner/svg/source/SourceView.h"

using testing::Eq;
using testing::Optional;

namespace donner::svg {
namespace {

constexpr std::string_view kMixed = R"(<text id="t">One<tspan id="s">two</tspan>three</text>)";

std::string Svg(std::string_view content) {
  return R"(<svg xmlns="http://www.w3.org/2000/svg">)" + std::string(content) + "</svg>";
}

SVGDocument ParseSource(std::string_view source, const parser::SVGParser::Options& options = {}) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  ParseResult<SVGDocument> result = parser::SVGParser::ParseSVG(source, warnings, options);
  EXPECT_THAT(result, NoParseError());
  return std::move(result).result();
}

source::SourceView OpenSourceView(std::string_view source,
                                  const parser::SVGParser::Options& options = {}) {
  source::SourceView::Options viewOptions;
  viewOptions.parseOptions = options;
  viewOptions.maximumSourceSize = options.maximumInputSize;
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  ParseResult<source::SourceView> result = source::SourceView::Open(source, warnings, viewOptions);
  EXPECT_THAT(result, NoParseError());
  return std::move(result).result();
}

source::SourceView OpenView(std::string_view content,
                            const parser::SVGParser::Options& options = {}) {
  return OpenSourceView(Svg(content), options);
}

SVGDocument Parse(std::string_view content, const parser::SVGParser::Options& options = {}) {
  return ParseSource(Svg(content), options);
}

SVGElement Get(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

TEST(SVGElementTextContent, ReadsDescendantsInDocumentOrder) {
  SVGDocument document = Parse(
      R"(<text id="t">a<tspan id="s">b<tspan>c</tspan>d</tspan><!--no--><![CDATA[<e>]]><a>f</a>&amp;</text>)");

  EXPECT_THAT(Get(document, "#t").textContent(), Eq("abcd<e>f&"));
  EXPECT_THAT(Get(document, "#s").textContent(), Eq("bcd"));
}

TEST(SVGElementTextContent, DoesNotReadComments) {
  SVGDocument document = Parse(
      R"(<g id="g"><!--1--><text>a<!--2-->b<tspan><!--3-->c</tspan></text><title>d<!--4--></title></g>)");

  EXPECT_THAT(Get(document, "#g").textContent(), Eq("abcd"));
}

TEST(SVGElementTextContent, DoesNotReadProcessingInstructions) {
  SVGDocument document = Parse(
      R"(<g id="g"><?p 1?><text>a<?p 2?>b<tspan><?p 3?>c</tspan></text><title>d<?p 4?></title></g>)");

  EXPECT_THAT(Get(document, "#g").textContent(), Eq("abcd"));
}

TEST(SVGElementTextContent, ReadsCDataSections) {
  SVGDocument document = Parse(
      R"(<g id="g"><text>a<![CDATA[<b>]]><tspan><![CDATA[&c]]></tspan></text><title><![CDATA[d]]></title></g>)");

  EXPECT_THAT(Get(document, "#g").textContent(), Eq("a<b>&cd"));
}

TEST(SVGElementTextContent, ReadsTextElementsInsideOtherElements) {
  SVGDocument document = Parse(
      R"(<g id="g"><title>T</title><text>a</text><g><desc>D</desc></g><metadata>M</metadata></g>)"
      R"(<style>rect{}</style><rect id="r"/>)");

  EXPECT_THAT(Get(document, "#g").textContent(), Eq("TaDM"));
  EXPECT_THAT(document.svgElement().textContent(), Eq("TaDMrect{}"));
  EXPECT_THAT(Get(document, "#r").textContent(), Eq(""));
}

TEST(SVGElementTextContent, ReadsCreatedElements) {
  SVGDocument document;
  SVGTextElement text = SVGTextElement::Create(document);
  SVGTSpanElement span = SVGTSpanElement::Create(document);
  span.appendText("b");
  text.appendText("a");
  text.appendChild(span);
  text.appendText("c");

  EXPECT_THAT(text.textContent(), Eq("abc"));
}

/// Read the text content on a thread with a stack of 256 KiB.
std::string TextContentOnSmallStack(const SVGElement& element) {
  struct Read {
    const SVGElement& element;
    std::string result;
  };
  Read read{.element = element, .result = {}};
  const auto run = [](void* argument) -> void* {
    auto& state = *static_cast<Read*>(argument);
    state.result = state.element.textContent().str();
    return nullptr;
  };

  pthread_attr_t attributes;
  EXPECT_THAT(pthread_attr_init(&attributes), Eq(0));
  EXPECT_THAT(pthread_attr_setstacksize(&attributes, 256 * 1024), Eq(0));
  pthread_t thread;
  const int started = pthread_create(&thread, &attributes, run, &read);
  pthread_attr_destroy(&attributes);
  EXPECT_THAT(started, Eq(0));
  if (started == 0) {
    EXPECT_THAT(pthread_join(thread, nullptr), Eq(0));
  }
  return read.result;
}

TEST(SVGElementTextContent, ReadsDeeplyNestedElements) {
  // An insertion visits every ancestor of the parent and every descendant of the child, so join
  // short chains instead of adding one element at a time to a deep tree.
  constexpr int kChains = 200;
  constexpr int kChainLength = 100;
  SVGDocument document;
  const SVGElement top = SVGGElement::Create(document);
  SVGElement parent = top;
  for (int i = 0; i < kChains; ++i) {
    const SVGElement chain = SVGGElement::Create(document);
    SVGElement last = chain;
    for (int j = 1; j < kChainLength; ++j) {
      const SVGElement child = SVGGElement::Create(document);
      last.appendChild(child);
      last = child;
    }
    parent.appendChild(chain);
    parent = last;
  }
  SVGTitleElement title = SVGTitleElement::Create(document);
  title.setTextContent("deep");
  parent.appendChild(title);

  if (kThreadingEnabled) {
    document.setThreadingMode(ThreadingMode::ConcurrentDom);  // The read is on another thread.
  }
  // A read that recursed once per level would overflow this stack.
  EXPECT_THAT(TextContentOnSmallStack(top), Eq("deep"));
}

TEST(SVGElementTextContent, SetterReplacesChildrenAndTheSource) {
  source::SourceView view = OpenView(kMixed);
  SVGDocument& document = view.document();
  SVGElement text = Get(document, "#t");

  EXPECT_THAT(text.setTextContent("new"), Succeeds());

  EXPECT_THAT(view.sourceText(), Eq(Svg(R"(<text id="t">new</text>)")));
  EXPECT_THAT(text.textContent(), Eq("new"));
  EXPECT_THAT(text.firstChild(), Eq(std::nullopt));
  EXPECT_THAT(document.querySelector("#s"), Eq(std::nullopt));
}

struct ContentCase {
  std::string_view name;     // Refers to a string literal.
  std::string_view tag;      // Refers to a string literal.
  std::string_view content;  // Refers to a string literal.
};

class SVGElementTextContentSource : public testing::TestWithParam<ContentCase> {};

TEST_P(SVGElementTextContentSource, SetterWritesTextThatReadsBack) {
  const auto& [name, tag, content] = GetParam();
  const auto element = [tag = tag](std::string_view inner) {
    return "<" + std::string(tag) + R"( id="t">)" + std::string(inner) + "</" + std::string(tag) +
           ">";
  };
  source::SourceView view = OpenView("<g>" + element(content) + "<rect/></g>");
  SVGDocument& document = view.document();
  SVGElement target = Get(document, "#t");

  for (const auto& [text, escaped] :
       {std::pair("a & b < c", "a &amp; b &lt; c"), std::pair("]]>", "]]&gt;"),
        std::pair("&amp;", "&amp;amp;"), std::pair(" x ", " x "), std::pair("", "")}) {
    SCOPED_TRACE(text);
    EXPECT_THAT(target.setTextContent(text), Succeeds());
    EXPECT_THAT(view.sourceText(), Eq(Svg("<g>" + element(escaped) + "<rect/></g>")));
    EXPECT_THAT(target.textContent(), Eq(text));

    SVGDocument reparsed = Parse("<g>" + element(escaped) + "<rect/></g>");
    EXPECT_THAT(Get(reparsed, "#t").textContent(), Eq(text));
    EXPECT_THAT(target.isEmptyForSelector(), Eq(Get(reparsed, "#t").isEmptyForSelector()));
  }
}

INSTANTIATE_TEST_SUITE_P(
    Contents, SVGElementTextContentSource,
    testing::Values(ContentCase{"Empty", "text", ""}, ContentCase{"Text", "text", "old"},
                    ContentCase{"CData", "text", "<![CDATA[<old>]]>"},
                    ContentCase{"MixedCData", "text", "a<![CDATA[b]]>c"},
                    ContentCase{"Comment", "text", "a<!--b-->c"},
                    ContentCase{"ProcessingInstruction", "text", "<?a b?>c"},
                    ContentCase{"Children", "text", "a<tspan>b<!--c--></tspan>d<tspan/>"},
                    ContentCase{"TSpan", "tspan", "a<tspan>b</tspan>"},
                    ContentCase{"Link", "a", "a<rect/>"}, ContentCase{"Title", "title", "a<g/>b"},
                    ContentCase{"Desc", "desc", "<![CDATA[a]]>"},
                    ContentCase{"Metadata", "metadata", "<x:a xmlns:x='urn:x'>b</x:a>"},
                    ContentCase{"Style", "style", "<![CDATA[rect{}]]>"},
                    ContentCase{"EmptyStyle", "style", ""},
                    ContentCase{"Script", "script", "a<![CDATA[<b]]>"},
                    ContentCase{"EmptyScript", "script", ""},
                    ContentCase{"EmptyCDataStyle", "style", "<![CDATA[]]>"}),
    [](const testing::TestParamInfo<ContentCase>& info) { return std::string(info.param.name); });

TEST(SVGElementTextContent, SetterExpandsASelfClosingElement) {
  source::SourceView view = OpenView(R"(<text id="t"/>)");
  SVGDocument& document = view.document();
  SVGElement text = Get(document, "#t");

  EXPECT_THAT(text.setTextContent(""), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(Svg(R"(<text id="t"/>)")));

  EXPECT_THAT(text.setTextContent("a"), Succeeds());
  EXPECT_THAT(view.sourceText(), Eq(Svg(R"(<text id="t">a</text>)")));
}

TEST(SVGElementTextContent, SetterWorksInADocumentWithEntities) {
  const std::string prefix =
      R"(<!DOCTYPE svg [<!ENTITY e "entity">]><svg xmlns="http://www.w3.org/2000/svg">)";
  source::SourceView view =
      OpenSourceView(prefix + R"(<text id="t">&e;<tspan>b</tspan></text></svg>)");
  SVGDocument& document = view.document();

  EXPECT_THAT(Get(document, "#t").setTextContent("a"), Succeeds());

  EXPECT_THAT(view.sourceText(), Eq(prefix + R"(<text id="t">a</text></svg>)"));
  EXPECT_THAT(Get(document, "#t").textContent(), Eq("a"));
}

TEST(SVGElementTextContent, SetterWithTheSameTextDoesNotEditTheSource) {
  source::SourceView view = OpenView(R"(<text id="t">a &amp; b</text>)");
  SVGDocument& document = view.document();
  const std::uint64_t version = view.sourceVersion();

  EXPECT_THAT(Get(document, "#t").setTextContent("a & b"), Succeeds());

  EXPECT_THAT(view.sourceVersion(), Eq(version));
}

TEST(SVGElementTextContent, SetterAddsOneRevisionForEachChange) {
  SVGDocument document = Parse(kMixed);
  std::uint64_t revision = document.handle()->revision();
  for (const std::string_view text : {"typed", "typed more", "", "again"}) {
    SCOPED_TRACE(text);

    EXPECT_THAT(Get(document, "#t").setTextContent(text), Succeeds());

    EXPECT_THAT(document.handle()->revision(), Eq(++revision));
  }
}

TEST(SVGElementTextContent, SetterAddsNoRevisionWithoutAChange) {
  SVGDocument document = Parse(R"(<text id="t">a</text><style id="s">a{}</style><g id="g"/>)");
  SVGTextElement created = SVGTextElement::Create(document);
  EXPECT_THAT(created.setTextContent("a"), Succeeds());
  const std::uint64_t revision = document.handle()->revision();

  EXPECT_THAT(created.setTextContent("a"), Succeeds());
  EXPECT_THAT(Get(document, "#t").setTextContent("a"), Succeeds());
  EXPECT_THAT(Get(document, "#s").setTextContent("a{}"), Succeeds());
  EXPECT_THAT(Get(document, "#g").setTextContent(""), Succeeds());
  EXPECT_THAT(Get(document, "#g").setTextContent("a"), IsDomError(DomErrorType::OperationError));

  EXPECT_THAT(document.handle()->revision(), Eq(revision));
}

TEST(SVGElementTextContent, SetterAddsOneRevisionOutsideTheSource) {
  SVGDocument document = Parse("");
  SVGTextElement text = SVGTextElement::Create(document);
  const std::uint64_t revision = document.handle()->revision();

  EXPECT_THAT(text.setTextContent("a"), Succeeds());

  EXPECT_THAT(document.handle()->revision(), Eq(revision + 1));
}

TEST(SVGElementTextContent, SourceEditAddsOneRevision) {
  SVGDocument document = Parse(R"(<text id="t">old</text>)");
  const std::uint64_t revision = document.handle()->revision();

  EXPECT_THAT(document.setElementTextContent(Get(document, "#t"), "typed").diagnostic,
              Eq(std::nullopt));

  EXPECT_THAT(document.handle()->revision(), Eq(revision + 1));
}

TEST(SVGElementTextContent, SetterWithTheSameTextMakesItTheTextOfADetachedElement) {
  for (const std::string_view content : {"", "a"}) {
    SCOPED_TRACE(content);
    source::SourceView view = OpenView(R"(<g id="from"/><g id="to"/>)");
    SVGDocument& document = view.document();
    SVGTextElement text = SVGTextElement::Create(document);
    EXPECT_THAT(text.setTextContent(content), Succeeds());
    Get(document, "#from").appendChild(text);
    text.remove();

    EXPECT_THAT(text.setTextContent(content), Succeeds());
    text.appendText("b");
    Get(document, "#to").appendChild(text);

    EXPECT_THAT(view.sourceText(), testing::HasSubstr(">" + std::string(content) + "b</text></g>"));
  }
}

TEST(SVGElementTextContent, SetterWithAnEmptyTextMakesADetachedElementEmpty) {
  SVGDocument document = Parse(R"(<g id="g">a</g>)");
  SVGElement group = Get(document, "#g");
  group.remove();
  EXPECT_THAT(group.isEmptyForSelector(), Eq(false));

  EXPECT_THAT(group.setTextContent(""), Succeeds());

  EXPECT_THAT(group.isEmptyForSelector(), Eq(true));
}

// Each check looks at every stylesheet.
TEST(SVGElementTextContent, ManyTextsNeedOnlyAFewChecksOfTheStylesheets) {
  std::string texts;
  for (int i = 0; i < 100; ++i) {
    texts += "<![CDATA[a]]>b<!-- c -->";
  }
  const auto checksFor = [](SVGDocument& document, const auto& change) {
    const auto& context = document.registry().ctx().get<components::SVGDocumentContext>();
    const std::uint64_t before = context.textContentStyleChecks;
    change();
    return context.textContentStyleChecks - before;
  };
  for (const std::string_view tag : {"g", "text", "title", "style", "script"}) {
    for (const auto& [isRemoved, hasSource] : {std::pair(false, false), std::pair(true, false),
                                               std::pair(false, true), std::pair(true, true)}) {
      for (const std::string_view newText : {"", "new"}) {
        SCOPED_TRACE(testing::Message() << tag << (hasSource ? " with source" : "")
                                        << (isRemoved ? " removed '" : " '") << newText);
        SVGDocument document =
            Parse("<" + std::string(tag) + " id=\"e\">" + texts + "</" + std::string(tag) + ">");
        std::optional<source::SourceView> view;
        if (hasSource) {
          Expected<source::SourceView, DomError> attached = source::SourceView::Attach(document);
          ASSERT_TRUE(attached.has_value()) << attached.error().message;
          view.emplace(std::move(*attached));
        }
        SVGElement element = Get(document, "#e");
        EXPECT_THAT(checksFor(document, [&] { std::ignore = element.cloneNode(true); }), Eq(0u));
        if (isRemoved) {
          element.remove();
        }
        EXPECT_THAT(checksFor(document, [&] { std::ignore = element.setTextContent(newText); }),
                    testing::Le(4u));
      }
    }
  }
}

// The texts around the removed element are one text in the source, but stay two nodes.
TEST(SVGElementTextContent, InsertingManyTextsNeedsOnlyAFewChecksOfTheStylesheets) {
  std::string texts;
  for (int i = 0; i < 100; ++i) {
    texts += "<![CDATA[a]]>";
  }
  source::SourceView view = OpenView(R"(<g id="g">x<a/>y)" + texts + "</g>");
  SVGDocument& document = view.document();
  SVGElement group = Get(document, "#g");
  group.remove();
  group.firstChild()->remove();
  const auto& context = document.registry().ctx().get<components::SVGDocumentContext>();
  const std::uint64_t before = context.textContentStyleChecks;
  document.svgElement().appendChild(group);
  EXPECT_THAT(context.textContentStyleChecks - before, testing::Le(4u));
  EXPECT_THAT(group.textContent(), Eq("xy" + std::string(100, 'a')));
  EXPECT_THAT(view.sourceText(), testing::HasSubstr("<g id=\"g\">xy" + texts + "</g>"));
}

TEST(SVGElementTextContent, RefusedTextKeepsAnimatedValues) {
  SVGDocument document = Parse(
      R"(<g id="g"><animateTransform attributeName="transform" type="translate" from="10" to="10" dur="5s"/></g>)");
  document.setTime(1.0);
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  components::RenderingContext(document.registry()).instantiateRenderTree(false, warnings);
  SVGGElement group = Get(document, "#g").cast<SVGGElement>();
  const Transform2d animated = Transform2d::Translate(10, 0);
  EXPECT_THAT(group.transform(), TransformEq(animated));

  EXPECT_THAT(group.setTextContent("a"), IsDomError(DomErrorType::OperationError));

  EXPECT_THAT(group.transform(), TransformEq(animated));
}

TEST(SVGElementTextContent, SetterRestoresAnimatedValuesIfTheTextChanges) {
  const Transform2d animated = Transform2d::Translate(10, 0);
  for (const auto& [text, expected] : {std::pair("old", animated), std::pair("new", Transform2d()),
                                       std::pair("", Transform2d())}) {
    SCOPED_TRACE(text);
    SVGDocument document = Parse(
        R"(<text id="t">old</text><animateTransform href="#t" attributeName="transform" type="translate" from="10" to="10" dur="5s"/>)");
    document.setTime(1.0);
    ParseWarningSink warnings = ParseWarningSink::Disabled();
    components::RenderingContext(document.registry()).instantiateRenderTree(false, warnings);
    SVGTextElement element = Get(document, "#t").cast<SVGTextElement>();
    EXPECT_THAT(element.transform(), TransformEq(animated));

    EXPECT_THAT(element.setTextContent(text), Succeeds());

    EXPECT_THAT(element.transform(), TransformEq(expected));
  }
}

TEST(SVGElementTextContent, SetterRestoresAnimatedValuesWithoutSource) {
  SVGDocument document;
  SVGTextElement text = SVGTextElement::Create(document);
  SVGAnimateTransformElement animation = SVGAnimateTransformElement::Create(document);
  EXPECT_THAT(animation.setAttribute("attributeName", "transform"), Succeeds());
  EXPECT_THAT(animation.setAttribute("type", "translate"), Succeeds());
  EXPECT_THAT(animation.setAttribute("from", "10"), Succeeds());
  EXPECT_THAT(animation.setAttribute("to", "10"), Succeeds());
  EXPECT_THAT(animation.setAttribute("dur", "5s"), Succeeds());
  text.appendChild(animation);
  document.svgElement().appendChild(text);
  document.setTime(1.0);
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  components::RenderingContext(document.registry()).instantiateRenderTree(false, warnings);
  EXPECT_THAT(text.transform(), TransformEq(Transform2d::Translate(10, 0)));

  EXPECT_THAT(text.setTextContent("new"), Succeeds());

  EXPECT_THAT(text.transform(), TransformEq(Transform2d()));
}

TEST(SVGElementTextContent, SetterReplacesTextThatIsNotInTheSource) {
  for (const std::string_view content : {"", "a"}) {
    SCOPED_TRACE(content);
    source::SourceView view = OpenView(R"(<text id="t">)" + std::string(content) + "</text>");
    SVGDocument& document = view.document();
    SVGTextElement text = Get(document, "#t").cast<SVGTextElement>();
    text.appendText("b");

    EXPECT_THAT(text.setTextContent(content), Succeeds());

    EXPECT_THAT(text.textContent(), Eq(content));
    EXPECT_THAT(view.sourceText(), Eq(Svg(R"(<text id="t">)" + std::string(content) + "</text>")));
  }
}

TEST(SVGElementTextContent, SetterAcceptsTheStoredTextOfTheElement) {
  SVGDocument document = Parse(R"(<text id="t">a long text<tspan/></text>)");
  SVGElement text = Get(document, "#t");
  const std::string_view stored = text.entityHandle().get<components::TextComponent>().text;

  EXPECT_THAT(text.setTextContent(stored), Succeeds());

  EXPECT_THAT(text.textContent(), Eq("a long text"));
}

TEST(SVGElementTextContent, SetterAcceptsTextOfTheSource) {
  source::SourceView view = OpenView(kMixed);
  SVGDocument& document = view.document();
  SVGElement text = Get(document, "#t");
  const std::string_view source = view.sourceText();

  EXPECT_THAT(text.setTextContent(source.substr(source.find("One"), 3)), Succeeds());

  EXPECT_THAT(text.textContent(), Eq("One"));
}

TEST(SVGElementTextContent, SetterRemovesEveryChildOfAnyElementWithAnEmptyText) {
  source::SourceView view = OpenView(R"(<g id="g">a<rect/><!--b--><g><circle/></g></g>)");
  SVGDocument& document = view.document();

  EXPECT_THAT(Get(document, "#g").setTextContent(""), Succeeds());

  EXPECT_THAT(view.sourceText(), Eq(Svg(R"(<g id="g"></g>)")));
  EXPECT_THAT(Get(document, "#g").firstChild(), Eq(std::nullopt));
  EXPECT_THAT(Get(document, "#g").isEmptyForSelector(), Eq(true));
}

TEST(SVGElementTextContent, RefusedTextLeavesElementAndChildrenUnchanged) {
  parser::SVGParser::Options options;
  options.maximumParsedPayloadSize = 32'768;
  const std::string source =
      std::string(kMixed) + R"(<style id="css">rect{}</style><g id="g"><rect/></g>)";
  source::SourceView view = OpenView(source, options);
  SVGDocument& document = view.document();

  for (const auto& [selector, text] :
       {std::pair("#t", std::string("\x01")), std::pair("#t", std::string("\xC3")),
        std::pair("#t", std::string(40'000, 'a')), std::pair("#css", std::string(40'000, 'a')),
        std::pair("#g", std::string("a"))}) {
    SCOPED_TRACE(selector);
    SVGElement element = Get(document, selector);
    const std::string before = element.textContent().str();
    const std::optional<SVGElement> childBefore = element.firstChild();

    EXPECT_THAT(element.setTextContent(text), IsDomError(DomErrorType::OperationError));

    EXPECT_THAT(view.sourceText(), Eq(Svg(source)));
    EXPECT_THAT(element.textContent(), Eq(before));
    EXPECT_THAT(element.firstChild(), Eq(childBefore));
  }
}

TEST(SVGElementTextContent, RefusedSourceEditKeepsTheChildren) {
  const std::string source = R"(<g id="g"><rect/></g>)";
  source::SourceView view = OpenView(source);
  SVGDocument& document = view.document();
  const SVGElement group = Get(document, "#g");
  const std::optional<SVGElement> child = group.firstChild();

  const xml::ApplySourceEditResult result = document.setElementTextContent(group, "a");

  EXPECT_THAT(result.applied, Eq(false));
  EXPECT_THAT(result.diagnostic, testing::Ne(std::nullopt));
  EXPECT_THAT(child, testing::Ne(std::nullopt));
  EXPECT_THAT(group.firstChild(), Eq(child));
  EXPECT_THAT(view.sourceText(), Eq(Svg(source)));
}

/// A document in which the text "@" is replaced in the source, so that the element `#t` ends there
/// and another element `#u` starts.
struct SplitCase {
  std::string_view source;
  std::string_view replacement;
};

// Typing splits `#u` off `#t`. Replacing everything up to the closing tag that `#t` had before
// would remove `#u`.
TEST(SVGElementTextContent, SetterKeepsAnElementSplitOffInTheSource) {
  constexpr std::string_view kSplitText = R"(b</text><text id="u">c)";
  constexpr std::string_view kSplitGroup = R"(b</g><g id="u">c)";
  for (const auto& [content, replacement] : {
           SplitCase{R"(<text id="t">a<tspan/>@</text>)", kSplitText},
           SplitCase{R"(<text id="t">a<tspan/>@<tspan/>d</text>)", kSplitText},
           SplitCase{R"(<text id="t">a<tspan/>d<tspan/>@</text>)", kSplitText},
           SplitCase{R"(<text id="t">a<!--c--><tspan/>@</text>)", kSplitText},
           SplitCase{R"(<text id="t">a<tspan/><!--c-->@</text>)", kSplitText},
           SplitCase{R"(<text id="t">a<tspan/><![CDATA[c]]>@</text>)", kSplitText},
           SplitCase{R"(<text id="t">a<tspan/><?c d?>@</text>)", kSplitText},
           SplitCase{R"(<text id="t">a<tspan/>@</text>)",
                     R"(b</text><text>c</text><text id="u">d)"},
           SplitCase{R"(<g id="t"><rect/>@</g>)", kSplitGroup},
           SplitCase{R"(<g id="t"><g><rect/>@</g></g>)", R"(b</g></g><g id="u"><g>c)"},
       }) {
    for (const std::string_view text : {"new", ""}) {
      SCOPED_TRACE(testing::Message() << content << " " << replacement << " \"" << text << '"');
      source::SourceView view = OpenView(content);
      SVGDocument& document = view.document();
      const std::size_t start = view.sourceText().find('@');
      const source::SourceEditResult edit = view.applyEdit(source::SourceEdit{
          .start = start,
          .end = start + 1,
          .replacement = std::string(replacement),
          .expectedVersion = view.sourceVersion(),
      });
      ASSERT_THAT(edit.accepted, Eq(true));
      const std::optional<SVGElement> split = document.querySelector("#u");
      ASSERT_THAT(split, testing::Ne(std::nullopt));
      const RcString splitText = split->textContent();
      SVGElement element = Get(document, "#t");
      const std::string source(view.sourceText());
      const std::string rest = source.substr(view.nodeRange(element).value().end.offset.value());

      // A `<g>` can only be emptied.
      const bool takesText = text.empty() || element.type() == ElementType::Text;
      if (takesText) {
        EXPECT_THAT(element.setTextContent(text), Succeeds());
        EXPECT_THAT(element.textContent(), Eq(text));
      } else {
        EXPECT_THAT(element.setTextContent(text), IsDomError(DomErrorType::OperationError));
        EXPECT_THAT(view.sourceText(), Eq(source));
      }

      EXPECT_THAT(document.querySelector("#u"), Eq(split));
      EXPECT_THAT(split->textContent(), Eq(splitText));
      const std::string written(view.sourceText());
      EXPECT_THAT(written, testing::EndsWith(rest));
      EXPECT_THAT(ParseSource(written).svgElement().textContent(),
                  Eq(document.svgElement().textContent()));
    }
  }
}

TEST(SVGElementTextContent, SetterReplacesContentThatLooksLikeTags) {
  for (const std::string_view content :
       {R"(a<!--</text><b>--><tspan/>b<![CDATA[</text><b>]]><tspan/>c)",
        R"(<?p </text> ?><a>b<tspan x="1">c</tspan ></a><!--c--> )",
        R"(<tspan><![CDATA[<]]></tspan><tspan dx=">"/>)"}) {
    SCOPED_TRACE(content);
    source::SourceView view =
        OpenView(R"(<text id="t">)" + std::string(content) + "</text><rect/>");
    SVGDocument& document = view.document();

    EXPECT_THAT(Get(document, "#t").setTextContent("new"), Succeeds());

    EXPECT_THAT(view.sourceText(), Eq(Svg(R"(<text id="t">new</text><rect/>)")));
  }
}

TEST(SVGElementTextContent, TextOverTheSourceLimitIsRefused) {
  parser::SVGParser::Options options;
  options.maximumInputSize = Svg(kMixed).size() + 10;
  source::SourceView view = OpenView(kMixed, options);
  SVGDocument& document = view.document();
  SVGElement text = Get(document, "#t");

  EXPECT_THAT(text.setTextContent(std::string(200, 'a')), IsDomError(DomErrorType::OperationError));

  EXPECT_THAT(view.sourceText(), Eq(Svg(kMixed)));
  EXPECT_THAT(text.textContent(), Eq("Onetwothree"));
}

TEST(SVGElementTextContent, SetterWorksAtTheNodeLimit) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  parser::SVGParser::Options options;
  options.maximumTreeNodes = 1;
  while (parser::SVGParser::ParseSVG(Svg(kMixed), warnings, options).hasError()) {
    ++options.maximumTreeNodes;
  }
  source::SourceView view = OpenView(kMixed, options);
  SVGDocument& document = view.document();

  EXPECT_THAT(Get(document, "#t").setTextContent("a"), Succeeds());

  EXPECT_THAT(view.sourceText(), Eq(Svg(R"(<text id="t">a</text>)")));
}

TEST(SVGElementTextContent, RemovedChildrenCanBeInsertedAgain) {
  source::SourceView view = OpenView(kMixed);
  SVGDocument& document = view.document();
  SVGElement text = Get(document, "#t");
  SVGElement span = Get(document, "#s");

  EXPECT_THAT(text.setTextContent("a"), Succeeds());
  EXPECT_THAT(span.parentElement(), Eq(std::nullopt));
  EXPECT_THAT(span.textContent(), Eq("two"));

  text.appendChild(span);
  EXPECT_THAT(view.sourceText(), Eq(Svg(R"(<text id="t">a<tspan id="s">two</tspan></text>)")));
  EXPECT_THAT(text.textContent(), Eq("atwo"));
  EXPECT_THAT(document.querySelector("#s"), Optional(Eq(span)));
}

TEST(SVGElementTextContent, SetterOnADetachedElementDoesNotEditTheSource) {
  source::SourceView view = OpenView(std::string(kMixed) + R"(<g id="g"/>)");
  SVGDocument& document = view.document();
  SVGElement text = Get(document, "#t");
  text.remove();
  const std::string source(view.sourceText());

  EXPECT_THAT(text.setTextContent("a"), Succeeds());

  EXPECT_THAT(view.sourceText(), Eq(source));
  EXPECT_THAT(text.textContent(), Eq("a"));
  EXPECT_THAT(text.firstChild(), Eq(std::nullopt));

  Get(document, "#g").appendChild(text);
  EXPECT_THAT(view.sourceText(), Eq(Svg(R"(<g id="g"><text id="t">a</text></g>)")));
  EXPECT_THAT(text.textContent(), Eq("a"));
}

/// Append an element with the text "old" to \p parent, but not to the source.
SVGElement AppendOutsideSource(SVGDocument& document, const SVGElement& parent) {
  xml::XMLDocument xmlDocument = document.xmlDocument();
  xml::XMLNode text = xml::XMLNode::CreateElementNode(xmlDocument, "text");
  text.setAttribute("id", "added");
  text.appendChild(xml::XMLNode::CreateDataNode(xmlDocument, "old"));
  xml::XMLNode::TryCast(parent.entityHandle())->appendChild(text);
  return Get(document, "#added");
}

TEST(SVGElementTextContent, SetterOnAnElementOutsideTheSourceDoesNotEditTheSource) {
  source::SourceView view = OpenView(R"(<g id="g"/>)");
  SVGDocument& document = view.document();
  // Detached element is outside the source; mutating it does not touch sourceText().
  SVGTextElement detached = SVGTextElement::Create(document);
  EXPECT_THAT(detached.setTextContent("new"), Succeeds());
  EXPECT_THAT(detached.textContent(), Eq("new"));
  EXPECT_THAT(view.sourceText(), Eq(Svg(R"(<g id="g"/>)")));

  // Attaching an XMLNode element into the observed document reflects it into sourceText() (#3429).
  SVGElement text = AppendOutsideSource(document, Get(document, "#g"));
  EXPECT_THAT(text.setTextContent("updated"), Succeeds());
  EXPECT_THAT(text.textContent(), Eq("updated"));
  EXPECT_THAT(view.sourceText(), Eq(Svg(R"(<g id="g"><text id="added">updated</text></g>)")));
}

TEST(SVGElementTextContent, SetterRemovesChildrenThatAreNotInTheSource) {
  for (const std::string_view newText : {"", "a", "b"}) {
    SCOPED_TRACE(newText);
    source::SourceView view = OpenView(R"(<text id="t">a</text>)");
    SVGDocument& document = view.document();
    SVGElement text = Get(document, "#t");
    const SVGElement added = AppendOutsideSource(document, text);

    EXPECT_THAT(text.setTextContent(newText), Succeeds());

    EXPECT_THAT(text.textContent(), Eq(newText));
    EXPECT_THAT(text.firstChild(), Eq(std::nullopt));
    EXPECT_THAT(added.parentElement(), Eq(std::nullopt));
    EXPECT_THAT(view.sourceText(), Eq(Svg(R"(<text id="t">)" + std::string(newText) + "</text>")));
  }
}

TEST(SVGElementTextContent, SetterWithTheOldTextRemovesNodesThatAreNotInTheSource) {
  for (const bool comment : {false, true}) {
    SCOPED_TRACE(comment ? "comment" : "text");
    source::SourceView view = OpenView(R"(<text id="t">a</text>)");
    SVGDocument& document = view.document();
    SVGElement text = Get(document, "#t");
    xml::XMLDocument xmlDocument = document.xmlDocument();
    xml::XMLNode node = xml::XMLNode::TryCast(text.entityHandle()).value();
    node.appendChild(comment ? xml::XMLNode::CreateCommentNode(xmlDocument, "b")
                             : xml::XMLNode::CreateDataNode(xmlDocument, "b"));

    EXPECT_THAT(text.setTextContent("a"), Succeeds());

    EXPECT_THAT(text.textContent(), Eq("a"));
    ASSERT_THAT(node.firstChild(), testing::Ne(std::nullopt));
    EXPECT_THAT(node.firstChild()->type(), Eq(xml::XMLNode::Type::Data));
    EXPECT_THAT(node.firstChild()->value(), testing::Optional(Eq("a")));
    EXPECT_THAT(node.firstChild()->nextSibling(), Eq(std::nullopt));
    EXPECT_THAT(view.sourceText(), Eq(Svg(R"(<text id="t">a</text>)")));
  }
}

TEST(SVGElementTextContent, SetterOnCreatedElements) {
  SVGDocument document;
  SVGTextElement text = SVGTextElement::Create(document);
  document.svgElement().appendChild(text);
  text.appendText("a");
  const SVGTSpanElement span = SVGTSpanElement::Create(document);
  text.appendChild(span);
  SVGStyleElement style = SVGStyleElement::Create(document);

  EXPECT_THAT(text.setTextContent("b"), Succeeds());
  EXPECT_THAT(text.textContent(), Eq("b"));
  EXPECT_THAT(text.firstChild(), Eq(std::nullopt));
  EXPECT_THAT(span.parentElement(), Eq(std::nullopt));

  EXPECT_THAT(style.setTextContent("rect { fill: red }"), Succeeds());
  EXPECT_THAT(style.textContent(), Eq("rect { fill: red }"));

  style.setType("text/other");
  EXPECT_THAT(style.setTextContent("x"), Succeeds());
  EXPECT_THAT(style.textContent(), Eq("x"));
  EXPECT_THAT(style.contents(), Eq(""));
}

TEST(SVGElementTextContent, SetterOnAStyleElementChangesTheRules) {
  for (const std::string_view style : {R"(<style id="css">rect { fill: red }</style>)",
                                       R"(<style id="css"></style>)", R"(<style id="css"/>)"}) {
    SCOPED_TRACE(style);
    SVGDocument document = Parse(std::string(style) + R"(<rect id="r"/>)");
    SVGElement rect = Get(document, "#r");

    EXPECT_THAT(Get(document, "#css").setTextContent("rect { fill: lime }"), Succeeds());

    EXPECT_THAT(rect.getComputedStyle().fill.get(),
                Optional(PaintServer(PaintServer::Solid(css::Color(css::RGBA(0, 255, 0, 255))))));
  }
}

TEST(SVGElementTextContent, SetterRestylesForEmptyWithoutSource) {
  SVGDocument document;
  SVGStyleElement style = SVGStyleElement::Create(document);
  style.setContents("rect { fill: red } text:empty + rect { fill: lime }");
  SVGTextElement text = SVGTextElement::Create(document);
  const SVGRectElement rect = SVGRectElement::Create(document);
  document.svgElement().appendChild(style);
  document.svgElement().appendChild(text);
  document.svgElement().appendChild(rect);
  EXPECT_THAT(rect.getComputedStyle().fill.get(),
              Optional(PaintServer(PaintServer::Solid(css::Color(css::RGBA(0, 255, 0, 255))))));

  EXPECT_THAT(text.setTextContent("a"), Succeeds());

  EXPECT_THAT(rect.getComputedStyle().fill.get(),
              Optional(PaintServer(PaintServer::Solid(css::Color(css::RGBA(255, 0, 0, 255))))));
}

TEST(SVGElementTextContent, SetterWorksInConcurrentDomMode) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Documents have no locks without threading";
  }
  SVGDocument document = Parse(kMixed);
  document.setThreadingMode(ThreadingMode::ConcurrentDom);
  SVGElement text = Get(document, "#t");

  EXPECT_THAT(text.setTextContent("a"), Succeeds());

  EXPECT_THAT(text.textContent(), Eq("a"));
}

}  // namespace
}  // namespace donner::svg
