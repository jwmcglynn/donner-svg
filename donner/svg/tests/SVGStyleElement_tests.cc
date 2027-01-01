#include "donner/svg/SVGStyleElement.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "donner/base/FileOffset.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGRectElement.h"
#include "donner/svg/SVGStyleQuery.h"
#include "donner/svg/SVGTitleElement.h"
#include "donner/svg/components/AttributePayload.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/properties/PropertyRegistry.h"
#include "donner/svg/source/SourceView.h"

namespace donner::svg {
namespace {

std::string MakeManyRulesStylesheet(std::size_t ruleCount, std::string_view finalRule) {
  std::string css;
  css.reserve(ruleCount * 28 + finalRule.size());
  for (std::size_t i = 0; i < ruleCount; ++i) {
    css.append(".r");
    css.append(std::to_string(i));
    css.append(" { fill: red; }\n");
  }
  css.append(finalRule);
  return css;
}

/// The text of \p source at the position that \p positions has for each rule of \p sheet, or
/// "none" for a rule without a position.
std::vector<std::string> RuleTexts(std::string_view source,
                                   const components::StylesheetComponent& sheet,
                                   const components::StylesheetSourceMap& positions) {
  std::vector<std::string> texts;
  for (const css::SelectorRule& rule : sheet.stylesheet.rules()) {
    const std::optional<SourceRange> range = positions.mapToDocumentSource(rule.ruleSourceRange);
    texts.push_back(range.has_value() ? std::string(source.substr(range->start.offset.value(),
                                                                  range->end.offset.value() -
                                                                      range->start.offset.value()))
                                      : "none");
  }
  return texts;
}

TEST(SVGStyleElementTests, ContentsAreOnlyTheStylesheet) {
  SVGDocument document;
  SVGStyleElement style = SVGStyleElement::Create(document);
  EXPECT_THAT(style.contents(), testing::Eq(""));

  style.setContents("rect{}");
  SVGTitleElement title = SVGTitleElement::Create(document);
  EXPECT_THAT(title.setTextContent("a"), Succeeds());
  style.appendChild(title);
  EXPECT_THAT(style.contents(), testing::Eq("rect{}"));
  EXPECT_THAT(style.textContent(), testing::Eq("rect{}a"));

  style.setType("text/other");
  EXPECT_THAT(style.contents(), testing::Eq(""));
}

TEST(SVGStyleElementTests, DefaultsToCssType) {
  SVGDocument document;
  SVGStyleElement style = SVGStyleElement::Create(document);

  EXPECT_TRUE(style.isCssType());
}

/// The ids @p style's selectors name, in visit order; a case-insensitive one ends in " i".
std::vector<std::string> SelectorIds(const SVGStyleElement& style) {
  std::vector<std::string> ids;
  std::ignore = style.visitSelectorIds([&ids](const SVGStyleElement::SelectorId& selectorId) {
    ids.emplace_back(std::string(selectorId.id) + (selectorId.caseInsensitive ? " i" : ""));
    return true;
  });
  return ids;
}

TEST(SVGStyleElementTests, VisitSelectorIdsReadsParsedSelectorsOnly) {
  SVGDocument document;
  SVGStyleElement style = SVGStyleElement::Create(document);
  style.setContents(
      "/* #comment */ #subject { fill: red; } g > #ancestor rect { stroke: url(#declared); }\n"
      ":is(#inside) { fill: blue; } [title='#quoted'] { fill: green; }");

  // Comments, declarations and attribute-selector strings name no id.
  EXPECT_THAT(SelectorIds(style), ::testing::ElementsAre("ancestor", "inside", "subject"));

  int visited = 0;
  EXPECT_FALSE(style.visitSelectorIds(
      [&visited](const SVGStyleElement::SelectorId&) { return ++visited < 2; }));
  EXPECT_EQ(visited, 2) << "returning false stops the walk";

  style.setType("text/plain");
  style.setContents("#subject { fill: red; }");
  EXPECT_THAT(SelectorIds(style), ::testing::IsEmpty()) << "a non-CSS stylesheet names nothing";
}

TEST(SVGStyleElementTests, VisitSelectorIdsIncludesEqualityIdAttributeSelectors) {
  SVGDocument document;
  SVGStyleElement style = SVGStyleElement::Create(document);
  style.setContents(
      "#plain { fill: red } [id=\"quoted\"] { fill: red } rect[id=bare] { fill: red }\n"
      "[id=\"Mixed\" i] { fill: red } [ID=\"upper\"] { fill: red }\n"
      "[id^=\"prefix\"], [id$=suffix], [id*=sub], [id~=word], [id|=dash] { fill: red }\n"
      "[class=\"notid\"] { fill: red }");

  // `#id` selectors come first, then equality attribute literals; other operators are not ids.
  EXPECT_THAT(SelectorIds(style),
              ::testing::ElementsAre("plain", "Mixed i", "bare", "quoted", "upper"));
}

TEST(SVGStyleElementTests, VisitSelectorIdsIncludesLoadedImports) {
  SVGDocument document;
  SVGStyleElement style = SVGStyleElement::Create(document);
  style.setContents("@import 'theme.css'; #own { fill: red; }");
  EXPECT_THAT(SelectorIds(style), ::testing::ElementsAre("own")) << "the import has not loaded";

  // Install a loaded import the way the resource loader does, using a sheet parsed by another
  // style element.
  SVGStyleElement source = SVGStyleElement::Create(document);
  source.setContents("#imported { fill: blue; }");
  std::vector<css::Stylesheet> imported;
  imported.push_back(
      std::move(source.entityHandle().get<components::StylesheetComponent>().stylesheet));
  style.entityHandle().get<components::StylesheetComponent>().setImportedStylesheets(
      std::move(imported), /*generation=*/1, {{.importIndex = 0, .parentEntry = std::nullopt}});

  EXPECT_THAT(SelectorIds(style), ::testing::ElementsAre("imported", "own"));
}

TEST(SVGStyleElementTests, SetTypeControlsCssParsing) {
  SVGDocument document;
  SVGStyleElement style = SVGStyleElement::Create(document);

  style.setType("text/plain");
  EXPECT_FALSE(style.isCssType());

  style.setType("text/css");
  EXPECT_TRUE(style.isCssType());
}

TEST(SVGStyleElementTests, SetContentsOnlyParsesCssType) {
  SVGDocument document;
  SVGStyleElement style = SVGStyleElement::Create(document);

  style.setType("text/plain");
  style.setContents("rect { fill: red; }");
  auto& component = style.entityHandle().get<components::StylesheetComponent>();
  EXPECT_TRUE(component.stylesheet.rules().empty());

  style.setType("text/css");
  style.setContents("rect { fill: red; }");
  EXPECT_THAT(component.stylesheet.rules(), testing::SizeIs(1));
}

TEST(SVGStyleElementTests, SetContentsUpdatesParsedPayloadBudget) {
  ParseWarningSink warnings;
  auto parsed = parser::SVGParser::ParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style>.a { fill: red }</style><rect class="z" width="4" height="4"/></svg>)",
      warnings);
  ASSERT_FALSE(parsed.hasError());
  SVGDocument document = std::move(parsed.result());

  auto styleElement = document.querySelector("style");
  ASSERT_THAT(styleElement, testing::Ne(std::nullopt));
  SVGStyleElement style = styleElement->cast<SVGStyleElement>();

  const auto& budget = document.registry().ctx().get<components::ParsedPayloadResourceBudget>();
  const std::size_t initialBytes = budget.securityStats().stylesheetBytes;
  EXPECT_GT(initialBytes, 0u);
  const auto& component = style.entityHandle().get<components::StylesheetComponent>();

  const std::string largeCss = MakeManyRulesStylesheet(2000, ".z { fill: blue; }");
  style.setContents(largeCss);

  const auto& cssStats = component.stylesheet.securityStats();
  const std::optional<std::size_t> expectedProjected =
      components::ParsedPayloadResourceBudget::estimateProjectedContentBytes(largeCss.size(), 1);
  ASSERT_TRUE(expectedProjected.has_value());
  const std::optional<std::size_t> expectedBytes =
      components::ParsedPayloadResourceBudget::estimateStylesheetBytes(
          *expectedProjected, cssStats.componentValues, cssStats.declarations, cssStats.rules,
          component.selectorCacheBytes());
  ASSERT_TRUE(expectedBytes.has_value());
  EXPECT_EQ(budget.securityStats().stylesheetBytes, *expectedBytes);
  EXPECT_GT(budget.securityStats().stylesheetBytes, initialBytes);
  EXPECT_FALSE(budget.securityStats().rejected);

  // Replacing with a smaller stylesheet via setTextContent releases the excess charge.
  style.setTextContent(".z { fill: green; }");
  EXPECT_LT(budget.securityStats().stylesheetBytes, *expectedBytes);
  EXPECT_GT(budget.securityStats().stylesheetBytes, 0u);

  // Clearing the stylesheet releases its charge completely.
  style.setContents("");
  EXPECT_EQ(budget.securityStats().stylesheetBytes, 0u);
  EXPECT_THAT(component.stylesheet.rules(), testing::IsEmpty());
}

TEST(SVGStyleElementTests, SetContentsRefusesStylesheetExceedingBudget) {
  ParseWarningSink warnings;
  auto parsed = parser::SVGParser::ParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style>.a { fill: red; }</style><rect class="z" width="4" height="4"/></svg>)",
      warnings);
  ASSERT_FALSE(parsed.hasError());
  SVGDocument document = std::move(parsed.result());

  auto styleElement = document.querySelector("style");
  ASSERT_THAT(styleElement, testing::Ne(std::nullopt));
  SVGStyleElement style = styleElement->cast<SVGStyleElement>();

  // Install a lowered budget that fits the initial one-rule stylesheet but rejects a large one.
  auto& registry = document.registry();
  const std::size_t initialBytes =
      registry.ctx().get<components::ParsedPayloadResourceBudget>().securityStats().stylesheetBytes;
  ASSERT_GT(initialBytes, 0u);

  const std::size_t tightenedLimit = initialBytes + 4096;
  registry.ctx().erase<components::ParsedPayloadResourceBudget>();
  auto& budget = registry.ctx().emplace<components::ParsedPayloadResourceBudget>(
      components::ParsedPayloadResourceBudget::Limits{.maximumRetainedBytes = tightenedLimit});
  ASSERT_TRUE(budget.reserve(style.entityHandle().entity(), initialBytes,
                             components::ParsedPayloadResourceBudget::Category::Stylesheet));

  const std::string oversizedCss = MakeManyRulesStylesheet(200, ".z { fill: blue; }");
  style.setContents(oversizedCss);

  EXPECT_TRUE(budget.securityStats().rejected);
  EXPECT_EQ(budget.securityStats().rejectedReservations, 1u);
  EXPECT_EQ(budget.securityStats().stylesheetBytes, initialBytes);
  EXPECT_EQ(style.textContent(), RcString(".a { fill: red; }"));
  const auto& component = style.entityHandle().get<components::StylesheetComponent>();
  EXPECT_THAT(component.stylesheet.rules(), testing::SizeIs(1));
}

TEST(SVGStyleElementTests, StylesheetTypeReadsTheAttribute) {
  SVGDocument document;
  SVGStyleElement style = SVGStyleElement::Create(document);
  EXPECT_THAT(style.stylesheetType(), testing::Eq(""));

  style.setAttribute("type", "Text/CSS");
  EXPECT_THAT(style.stylesheetType(), testing::Eq("Text/CSS"));
  EXPECT_TRUE(style.isCssType());

  style.setType("text/plain");
  EXPECT_THAT(style.stylesheetType(), testing::Eq("text/plain"));
}

TEST(SVGStyleElementTests, MediaAndTitleReflectTheAttributes) {
  SVGDocument document;
  SVGStyleElement style = SVGStyleElement::Create(document);
  EXPECT_THAT(style.media(), testing::Eq(""));
  EXPECT_THAT(style.title(), testing::Eq(""));

  style.setMedia("print");
  style.setTitle("Night");
  EXPECT_THAT(style.media(), testing::Eq("print"));
  EXPECT_THAT(style.title(), testing::Eq("Night"));
  EXPECT_THAT(style.getAttribute("media"), testing::Optional(RcString("print")));
  EXPECT_THAT(style.getAttribute("title"), testing::Optional(RcString("Night")));

  style.setAttribute("media", "screen");
  EXPECT_THAT(style.media(), testing::Eq("screen"));
}

TEST(SVGStyleElementTests, DisabledNeedsACssStylesheet) {
  SVGDocument document;
  SVGStyleElement style = SVGStyleElement::Create(document);
  style.setContents("rect { fill: red; }");
  EXPECT_FALSE(style.disabled());

  style.setDisabled(true);
  EXPECT_TRUE(style.disabled());
  style.setDisabled(false);
  EXPECT_FALSE(style.disabled());

  style.setType("text/plain");
  style.setDisabled(true);
  EXPECT_FALSE(style.disabled());
  style.setType("text/css");
  EXPECT_FALSE(style.disabled());

  // The state belongs to the contents, which another type keeps.
  style.setDisabled(true);
  style.setType("text/plain");
  EXPECT_FALSE(style.disabled());
  style.setType("text/css");
  EXPECT_TRUE(style.disabled());
}

/// Color of the first rectangle of a document.
std::optional<PaintServer> RectFill(SVGDocument& document) {
  return document.querySelector("rect")->getComputedStyle().fill.get();
}

PaintServer SolidPaint(css::RGBA color) {
  return PaintServer::Solid(css::Color(color));
}

TEST(SVGStyleElementTests, SetRulesKeepsTheText) {
  ParseWarningSink warnings;
  auto parsed = parser::SVGParser::ParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style>rect { fill: red }</style><rect/></svg>)",
      warnings);
  ASSERT_FALSE(parsed.hasError());
  SVGDocument document = std::move(parsed.result());
  auto style = document.querySelector("style")->cast<SVGStyleElement>();
  EXPECT_THAT(style.rules().text, testing::Eq("rect { fill: red }"));
  const std::uint64_t version = style.rules().version;
  EXPECT_THAT(RectFill(document), testing::Optional(SolidPaint(css::RGBA(0xFF, 0, 0, 0xFF))));

  style.setDisabled(true);
  const std::optional<std::uint64_t> changed = style.setRules("rect { fill: blue }");
  EXPECT_THAT(changed, testing::Optional(testing::Ne(version)));
  EXPECT_THAT(style.rules().version, testing::Eq(changed));
  EXPECT_THAT(style.rules().text, testing::Eq("rect { fill: blue }"));
  EXPECT_THAT(style.contents(), testing::Eq("rect { fill: red }"));
  EXPECT_THAT(style.textContent(), testing::Eq("rect { fill: red }"));
  EXPECT_TRUE(style.disabled());
  style.setDisabled(false);
  EXPECT_THAT(RectFill(document), testing::Optional(SolidPaint(css::RGBA(0, 0, 0xFF, 0xFF))));

  auto clone = style.cloneNode(true).cast<SVGStyleElement>();
  EXPECT_THAT(clone.rules().text, testing::Eq("rect { fill: red }"));

  // The same text again is a new stylesheet as well.
  style.setContents("rect { fill: red }");
  EXPECT_THAT(style.rules().text, testing::Eq("rect { fill: red }"));
  EXPECT_THAT(style.rules().version, testing::AllOf(testing::Ne(version), testing::Ne(changed)));
  EXPECT_THAT(RectFill(document), testing::Optional(SolidPaint(css::RGBA(0xFF, 0, 0, 0xFF))));
}

TEST(SVGStyleElementTests, SetRulesNeedsACssStylesheet) {
  SVGDocument document;
  SVGStyleElement style = SVGStyleElement::Create(document);
  EXPECT_THAT(style.rules().text, testing::Eq(""));
  style.setType("text/plain");
  EXPECT_THAT(style.setRules("rect { fill: blue }"), testing::Eq(std::nullopt));
  EXPECT_THAT(style.rules().text, testing::Eq(""));
}

TEST(SVGStyleElementTests, SetRulesRefusesStylesheetExceedingBudget) {
  SVGDocument document;
  SVGStyleElement style = SVGStyleElement::Create(document);
  auto& context = document.registry().ctx();
  context.erase<components::ParsedPayloadResourceBudget>();
  context.emplace<components::ParsedPayloadResourceBudget>(
      components::ParsedPayloadResourceBudget::Limits{.maximumRetainedBytes = 100'000});
  EXPECT_THAT(style.setRules("rect { fill: blue }"), testing::Ne(std::nullopt));
  const std::uint64_t version = style.rules().version;
  EXPECT_THAT(style.setRules(MakeManyRulesStylesheet(200, "a { }")), testing::Eq(std::nullopt));
  EXPECT_THAT(style.rules().text, testing::Eq("rect { fill: blue }"));
  EXPECT_THAT(style.rules().version, testing::Eq(version));
}

/// New rules would hide that the style sheet of the element was lost to a limit.
TEST(SVGStyleElementTests, SetRulesKeepsTheMarkOfALostStylesheet) {
  parser::SVGParser::Options options;
  options.maximumContentProjectionChunks = 2;
  ParseWarningSink warnings;
  auto parsed = parser::SVGParser::ParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style>rect { fill: red }<![CDATA[ ]]><!-- -->)"
      R"(<![CDATA[ ]]></style><rect/></svg>)",
      warnings, options);
  ASSERT_FALSE(parsed.hasError());
  SVGDocument document = std::move(parsed.result());
  auto style = document.querySelector("style")->cast<SVGStyleElement>();
  const auto& budget = document.registry().ctx().get<components::ParsedPayloadResourceBudget>();
  ASSERT_THAT(budget.refusedContents(), testing::ElementsAre(style.entityHandle().entity()));

  EXPECT_THAT(style.setRules("rect { fill: blue }"), testing::Eq(std::nullopt));
  EXPECT_THAT(budget.refusedContents(), testing::ElementsAre(style.entityHandle().entity()));

  style.setContents("rect { fill: red }");
  EXPECT_THAT(budget.refusedContents(), testing::IsEmpty());
  EXPECT_THAT(style.setRules("rect { fill: blue }"), testing::Ne(std::nullopt));
}

/// The rules are not in the source, so an edit must not take them for what is there.
TEST(SVGStyleElementTests, SourceEditAfterSetRules) {
  // `lime` and `blue` have the same length, so the size of the text does not show the difference.
  constexpr std::string_view kSource =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style>rect { fill: lime } a { }</style>)"
      R"(<rect/></svg>)";
  ParseWarningSink warnings;
  auto opened = source::SourceView::Open(kSource, warnings);
  ASSERT_FALSE(opened.hasError());
  source::SourceView view = std::move(opened).result();
  SVGDocument& document = view.document();
  auto style = document.querySelector("style")->cast<SVGStyleElement>();
  ASSERT_THAT(style.setRules("rect { fill: blue } a { }"), testing::Ne(std::nullopt));

  const auto& sheet = style.entityHandle().get<components::StylesheetComponent>();
  EXPECT_THAT(RuleTexts(view.sourceText(), sheet,
                        components::FindStylesheetPositions(*style.entityHandle().registry(),
                                                            style.entityHandle().entity(), sheet)),
              testing::ElementsAre("none", "none"));
  const std::vector<SVGMatchedStyleRule> matched =
      CollectMatchedStyleRules(document.querySelector("rect").value(), true);
  ASSERT_THAT(matched, testing::Not(testing::IsEmpty()));
  for (const SVGMatchedStyleRule& rule : matched) {
    EXPECT_THAT(rule.ruleSourceRange, testing::Eq(std::nullopt));
    EXPECT_THAT(rule.declarationSourceRanges, testing::IsEmpty());
    ASSERT_THAT(rule.ruleCssRange, testing::Ne(std::nullopt));
    EXPECT_FALSE(VisitAuthoredStylesheetDeclarations(
        style, rule.ruleIndex, *rule.ruleCssRange,
        [](std::string_view, std::span<const css::Declaration>) {}));
  }

  const auto edit = [&view](std::string_view before, std::string_view after) {
    const std::size_t start = view.sourceText().find(before);
    return view
        .applyEdit(source::SourceEdit{.start = start,
                                      .end = start + before.size(),
                                      .replacement = std::string(after),
                                      .expectedVersion = view.sourceVersion()})
        .accepted;
  };
  EXPECT_TRUE(edit("<rect/>", "<rect id=\"r\"/>"));
  EXPECT_THAT(RectFill(document), testing::Optional(SolidPaint(css::RGBA(0, 0, 0xFF, 0xFF))));

  EXPECT_TRUE(edit("a { }", "b { }"));
  EXPECT_THAT(style.rules().text, testing::Eq("rect { fill: lime } b { }"));
  EXPECT_THAT(RectFill(document), testing::Optional(SolidPaint(css::RGBA(0, 0xFF, 0, 0xFF))));
}

TEST(SVGStyleElementTests, EnablingCssTypeEnforcesParsedPayloadBudget) {
  const std::string css = MakeManyRulesStylesheet(20, "rect { fill: green; }");
  const std::string source =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style>)" + css + R"(</style><rect/></svg>)";
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto parsed = parser::SVGParser::ParseSVG(source, warnings);
  ASSERT_TRUE(parsed.hasResult());

  SVGDocument document = std::move(parsed.result());
  auto styleElement = document.querySelector("style");
  ASSERT_THAT(styleElement, testing::Ne(std::nullopt));
  SVGStyleElement style = styleElement->cast<SVGStyleElement>();

  // The attributes of the document need 3008 bytes, and parsing the CSS more than 200 KiB.
  style.setType("text/plain");
  auto& registry = document.registry();
  registry.ctx().erase<components::ParsedPayloadResourceBudget>();
  auto& budget = registry.ctx().emplace<components::ParsedPayloadResourceBudget>(
      components::ParsedPayloadResourceBudget::Limits{.maximumRetainedBytes = 4096});

  const xml::ApplySourceEditResult result = document.setElementAttribute(style, "type", "text/css");
  ASSERT_THAT(result.diagnostic, testing::Ne(std::nullopt));
  EXPECT_THAT(result.diagnostic->reason, testing::HasSubstr("parsed-payload budget"));
  EXPECT_TRUE(budget.securityStats().rejected);
  EXPECT_EQ(budget.securityStats().rejectedReservations, 1u);
  const auto* component = style.entityHandle().try_get<components::StylesheetComponent>();
  ASSERT_NE(component, nullptr);
  EXPECT_TRUE(component->stylesheet.rules().empty());
}

/// A style sheet without room is not in use, also if it had room as text of another type.
TEST(SVGStyleElementTests, UsesTheRulesOfANewCssTypeOnceThereIsRoom) {
  SVGDocument document;
  auto& context = document.registry().ctx();
  context.erase<components::ParsedPayloadResourceBudget>();
  // An attribute needs 128 bytes, and 64 for each byte. Reading the CSS needs 3142 bytes.
  const auto& budget = context.emplace<components::ParsedPayloadResourceBudget>(
      components::ParsedPayloadResourceBudget::Limits{.maximumRetainedBytes = 6144});
  SVGStyleElement style = SVGStyleElement::Create(document);
  style.setContents("a{x:1}");
  style.setType("text/plain");
  EXPECT_THAT(document.svgElement().appendChild(style), Succeeds());
  {
    SVGRectElement rect = SVGRectElement::Create(document);
    EXPECT_THAT(rect.setAttribute("x", std::string(61, '1')), Succeeds());
    // The first elements get the budget.
    EXPECT_THAT(document.svgElement().insertBefore(rect, style), Succeeds());

    style.setType("text/css");
    EXPECT_THAT(style.contents(), testing::Eq(""));
    EXPECT_THAT(budget.securityStats().stylesheetBytes, testing::Eq(0u));
    rect.remove();
  }
  document.setTime(1);
  EXPECT_THAT(style.contents(), testing::Eq("a{x:1}"));
  EXPECT_THAT(style.entityHandle().get<components::StylesheetComponent>().stylesheet.rules(),
              testing::SizeIs(1));
}

TEST(SVGStyleElementTests, NonCssSetContentsEnforcesParsedPayloadBudget) {
  SVGDocument document;
  SVGStyleElement style = SVGStyleElement::Create(document);
  style.setType("text/plain");
  style.setContents("initial");

  auto& registry = document.registry();
  const std::size_t initialBytes =
      registry.ctx().get<components::ParsedPayloadResourceBudget>().securityStats().stylesheetBytes;
  registry.ctx().erase<components::ParsedPayloadResourceBudget>();
  auto& budget = registry.ctx().emplace<components::ParsedPayloadResourceBudget>(
      components::ParsedPayloadResourceBudget::Limits{.maximumRetainedBytes = initialBytes + 64});
  ASSERT_TRUE(budget.reserve(style.entityHandle().entity(), initialBytes,
                             components::ParsedPayloadResourceBudget::Category::Stylesheet));

  const std::string oversized(256, 'x');
  style.setContents(oversized);

  EXPECT_TRUE(budget.securityStats().rejected);
  EXPECT_EQ(budget.securityStats().rejectedReservations, 1u);
  EXPECT_EQ(budget.securityStats().stylesheetBytes, initialBytes);
  EXPECT_EQ(style.textContent(), RcString("initial"));
}

TEST(SVGStyleElementTests, NonCssSetTextContentRetainsBudgetAcrossElements) {
  constexpr std::size_t kTextSize = 300;
  const std::optional<std::size_t> projected =
      components::ParsedPayloadResourceBudget::estimateProjectedContentBytes(kTextSize, 1);
  ASSERT_THAT(projected, testing::Ne(std::nullopt));
  const std::optional<std::size_t> preflight =
      components::ParsedPayloadResourceBudget::estimateStylesheetPreflightBytes(kTextSize,
                                                                                *projected);
  ASSERT_THAT(preflight, testing::Ne(std::nullopt));

  SVGDocument document;
  auto& registry = document.registry();
  registry.ctx().erase<components::ParsedPayloadResourceBudget>();
  auto& budget = registry.ctx().emplace<components::ParsedPayloadResourceBudget>(
      components::ParsedPayloadResourceBudget::Limits{.maximumRetainedBytes = *preflight});

  SVGStyleElement first = SVGStyleElement::Create(document);
  first.setType("text/plain");
  ASSERT_THAT(first.setTextContent(std::string(kTextSize, 'a')), Succeeds());
  const std::size_t afterFirst = budget.securityStats().stylesheetBytes;
  EXPECT_EQ(afterFirst, *projected);

  SVGStyleElement second = SVGStyleElement::Create(document);
  second.setType("text/plain");
  const auto result = second.setTextContent(std::string(kTextSize, 'b'));
  ASSERT_THAT(result, testing::Not(Succeeds()));
  EXPECT_EQ(budget.securityStats().stylesheetBytes, afterFirst);
  EXPECT_EQ(second.textContent(), RcString(""));
}

TEST(SVGStyleElementTests, NonCssSourceEditEnforcesParsedPayloadBudget) {
  constexpr std::string_view kSource =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style id="s" type="text/plain">initial</style></svg>)";
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto opened = source::SourceView::Open(kSource, warnings);
  ASSERT_FALSE(opened.hasError());
  source::SourceView view = std::move(opened).result();
  SVGDocument& document = view.document();
  auto style = document.querySelector("#s")->cast<SVGStyleElement>();
  const std::optional<std::size_t> initialExpected =
      components::ParsedPayloadResourceBudget::estimateProjectedContentBytes(7, 1);
  ASSERT_THAT(initialExpected, testing::Ne(std::nullopt));

  // The new budget has the attributes and the contents of the document, and room for 64 bytes more.
  auto& registry = document.registry();
  const std::size_t attributeBytes =
      registry.ctx().get<components::ParsedPayloadResourceBudget>().securityStats().attributeBytes;
  registry.ctx().erase<components::ParsedPayloadResourceBudget>();
  auto& budget = registry.ctx().emplace<components::ParsedPayloadResourceBudget>(
      components::ParsedPayloadResourceBudget::Limits{.maximumRetainedBytes =
                                                          attributeBytes + *initialExpected + 64});
  ASSERT_TRUE(components::ReserveAttributes(document.svgElement().entityHandle()));
  ASSERT_TRUE(components::ReserveAttributes(style.entityHandle()));
  ASSERT_EQ(budget.securityStats().attributeBytes, attributeBytes);
  ASSERT_TRUE(budget.reserve(style.entityHandle().entity(), *initialExpected,
                             components::ParsedPayloadResourceBudget::Category::Stylesheet));

  const std::size_t start = kSource.find("initial");
  ASSERT_NE(start, std::string_view::npos);
  const auto accepted = view.applyEdit(source::SourceEdit{
      .start = start,
      .end = start + 7,
      .replacement = "updated!",
      .expectedVersion = view.sourceVersion(),
  });
  EXPECT_TRUE(accepted.accepted);
  EXPECT_THAT(accepted.diagnostic, testing::Eq(std::nullopt));
  const std::optional<std::size_t> updatedExpected =
      components::ParsedPayloadResourceBudget::estimateProjectedContentBytes(8, 1);
  ASSERT_THAT(updatedExpected, testing::Ne(std::nullopt));
  EXPECT_EQ(budget.securityStats().stylesheetBytes, *updatedExpected);
  EXPECT_EQ(style.entityHandle().get<components::StylesheetComponent>().text, RcString("updated!"));

  const std::string oversized(256, 'x');
  const auto rejected = view.applyEdit(source::SourceEdit{
      .start = start,
      .end = start + 8,
      .replacement = oversized,
      .expectedVersion = view.sourceVersion(),
  });
  EXPECT_THAT(rejected.diagnostic, testing::Ne(std::nullopt));
  EXPECT_TRUE(budget.securityStats().rejected);
  EXPECT_EQ(budget.securityStats().stylesheetBytes, *updatedExpected);
  EXPECT_EQ(style.entityHandle().get<components::StylesheetComponent>().text, RcString("updated!"));
}

/// The text of another type than CSS is kept as one string, so the number of its nodes does not
/// count.
TEST(SVGStyleElementTests, NonCssTextOfSeveralNodesReservesTheBytesOfOneText) {
  constexpr std::string_view kSource =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style id="s" type="text/plain">a <![CDATA[<b>]]> c</style></svg>)";
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto opened = source::SourceView::Open(kSource, warnings);
  ASSERT_FALSE(opened.hasError());
  source::SourceView view = std::move(opened).result();
  SVGDocument& document = view.document();
  const SVGElement style = document.querySelector("#s").value();
  const auto& budget = document.registry().ctx().get<components::ParsedPayloadResourceBudget>();
  const auto bytesOfOneText = [](std::string_view text) {
    return components::ParsedPayloadResourceBudget::estimateProjectedContentBytes(text.size(), 1)
        .value();
  };

  const std::size_t start = kSource.find("c</style>");
  ASSERT_NE(start, std::string_view::npos);
  const auto edited = view.applyEdit(source::SourceEdit{
      .start = start,
      .end = start + 1,
      .replacement = "d",
      .expectedVersion = view.sourceVersion(),
  });
  EXPECT_TRUE(edited.accepted);
  EXPECT_THAT(style.entityHandle().get<components::StylesheetComponent>().text,
              testing::Eq("a <b> d"));
  EXPECT_THAT(budget.securityStats().stylesheetBytes, testing::Eq(bytesOfOneText("a <b> d")));

  xml::XMLDocument xmlDocument = document.xmlDocument();
  xml::XMLNode::TryCast(style.entityHandle())
      ->appendChild(xml::XMLNode::CreateCDataNode(xmlDocument, "<e>"));
  EXPECT_THAT(style.entityHandle().get<components::StylesheetComponent>().text,
              testing::Eq("a <b> d<e>"));
  EXPECT_THAT(budget.securityStats().stylesheetBytes, testing::Eq(bytesOfOneText("a <b> d<e>")));
}

TEST(SVGStyleElementTests, NonCssXmlNodeMutationsAndTypeTransitionEnforceBudget) {
  constexpr std::size_t kLimit = 16384;
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto baseParsed = parser::SVGParser::ParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style id="s" type="text/plain">initial</style><style id="c">rect { fill: red; }</style></svg>)",
      warnings);
  ASSERT_FALSE(baseParsed.hasError());
  SVGDocument document = std::move(baseParsed).result();
  auto& registry = document.registry();
  registry.ctx().erase<components::ParsedPayloadResourceBudget>();
  auto& budget = registry.ctx().emplace<components::ParsedPayloadResourceBudget>(
      components::ParsedPayloadResourceBudget::Limits{.maximumRetainedBytes = kLimit});

  auto style = document.querySelector("#s")->cast<SVGStyleElement>();
  style.setContents("initial");
  ASSERT_GT(budget.securityStats().stylesheetBytes, 0u);

  xml::XMLDocument xmlDoc = document.xmlDocument();
  auto styleNode = *xml::XMLNode::TryCast(style.entityHandle());
  const std::string huge(100000, 'z');
  // appendChild over budget clears retained text and releases the reservation.
  styleNode.appendChild(xml::XMLNode::CreateDataNode(xmlDoc, std::string_view(huge)));
  EXPECT_TRUE(budget.securityStats().rejected);
  EXPECT_EQ(budget.securityStats().stylesheetBytes, 0u);
  EXPECT_EQ(style.entityHandle().get<components::StylesheetComponent>().text, RcString(""));

  // setValue over budget after a small setContents also clears retained text and reserves 0.
  while (auto child = styleNode.firstChild()) {
    styleNode.removeChild(*child);
  }
  style.setContents("small");
  ASSERT_GT(budget.securityStats().stylesheetBytes, 0u);
  styleNode.firstChild()->setValue(std::string_view(huge));
  EXPECT_EQ(budget.securityStats().stylesheetBytes, 0u);
  EXPECT_EQ(style.entityHandle().get<components::StylesheetComponent>().text, RcString(""));

  // Small setContents followed by an unrelated source edit keeps its reservation intact.
  constexpr std::string_view kSourceSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style id="s" type="text/plain"></style><rect id="r"/></svg>)";
  auto openedSource = source::SourceView::Open(kSourceSvg, warnings);
  ASSERT_FALSE(openedSource.hasError());
  source::SourceView sourceView = std::move(openedSource).result();
  SVGDocument& sourceDoc = sourceView.document();
  auto sourceStyle = sourceDoc.querySelector("#s")->cast<SVGStyleElement>();
  sourceStyle.setContents("keep");
  auto& sourceBudget = sourceDoc.registry().ctx().get<components::ParsedPayloadResourceBudget>();
  const std::size_t expectedKeep =
      *components::ParsedPayloadResourceBudget::estimateProjectedContentBytes(4, 1);
  EXPECT_EQ(sourceBudget.securityStats().stylesheetBytes, expectedKeep);
  const std::size_t rectPos =
      sourceView.sourceText().find("/>", sourceView.sourceText().find("id=\"r\""));
  ASSERT_NE(rectPos, std::string_view::npos);
  const auto unrelated = sourceView.applyEdit(source::SourceEdit{
      .start = rectPos,
      .end = rectPos,
      .replacement = " width=\"5\"",
      .expectedVersion = sourceView.sourceVersion(),
  });
  EXPECT_TRUE(unrelated.accepted);
  EXPECT_THAT(unrelated.diagnostic, testing::Eq(std::nullopt));
  EXPECT_EQ(sourceBudget.securityStats().stylesheetBytes, expectedKeep);
  EXPECT_EQ(sourceStyle.entityHandle().get<components::StylesheetComponent>().text,
            RcString("keep"));

  // CSS -> non-CSS type transition releases parsed CSS cost and reserves retained raw text.
  while (auto child = styleNode.firstChild()) {
    styleNode.removeChild(*child);
  }
  style.setContents("keep");
  const std::size_t keepBytes = budget.securityStats().stylesheetBytes;
  EXPECT_EQ(keepBytes, expectedKeep);
  auto cssStyle = document.querySelector("#c")->cast<SVGStyleElement>();
  cssStyle.setContents("rect { fill: red; }");
  const std::size_t cssBytesBefore = budget.securityStats().stylesheetBytes;
  ASSERT_GT(cssBytesBefore, keepBytes);
  const std::size_t expectedRaw =
      *components::ParsedPayloadResourceBudget::estimateProjectedContentBytes(
          std::string_view("rect { fill: red; }").size(), 1);
  cssStyle.setType("text/plain");
  EXPECT_TRUE(
      cssStyle.entityHandle().get<components::StylesheetComponent>().stylesheet.rules().empty());
  EXPECT_EQ(cssStyle.entityHandle().get<components::StylesheetComponent>().text,
            RcString("rect { fill: red; }"));
  EXPECT_EQ(budget.securityStats().stylesheetBytes, keepBytes + expectedRaw);
}

TEST(SVGStyleElementTests,
     ManyCDataStyleReplacementParsesConstantTimesAndSourceEditStaysIncremental) {
  auto buildManyChunkSvg = []() {
    std::string svg = R"(<svg xmlns="http://www.w3.org/2000/svg"><style id="s">)";
    for (int i = 0; i < 800; ++i) {
      svg += "<![CDATA[/* c" + std::to_string(i) + " */]]><!-- m" + std::to_string(i) + " -->";
    }
    svg += "rect { fill: red; }</style><rect id=\"r\" width=\"10\" height=\"10\"/></svg>";
    return svg;
  };
  const std::string manyChunkSvg = buildManyChunkSvg();

  ParseWarningSink warnings = ParseWarningSink::Disabled();
  {
    auto parsed = parser::SVGParser::ParseSVG(manyChunkSvg, warnings);
    ASSERT_FALSE(parsed.hasError());
    SVGDocument doc = std::move(parsed).result();
    auto style = doc.querySelector("#s")->cast<SVGStyleElement>();
    const std::uint64_t revBefore =
        style.entityHandle().get<components::StylesheetComponent>().contentRevision();
    ASSERT_THAT(style.setTextContent("rect { fill: blue; }"), Succeeds());
    const std::uint64_t revAfter =
        style.entityHandle().get<components::StylesheetComponent>().contentRevision();
    EXPECT_EQ(revAfter - revBefore, 1u);
    EXPECT_EQ(style.contents(), RcString("rect { fill: blue; }"));
  }

  {
    auto parsed = parser::SVGParser::ParseSVG(manyChunkSvg, warnings);
    ASSERT_FALSE(parsed.hasError());
    SVGDocument doc = std::move(parsed).result();
    auto style = doc.querySelector("#s")->cast<SVGStyleElement>();
    const std::uint64_t revBefore =
        style.entityHandle().get<components::StylesheetComponent>().contentRevision();
    style.setContents("rect { fill: lime; }");
    const std::uint64_t revAfter =
        style.entityHandle().get<components::StylesheetComponent>().contentRevision();
    EXPECT_EQ(revAfter - revBefore, 1u);
    EXPECT_EQ(style.contents(), RcString("rect { fill: lime; }"));
  }

  // Incremental source edit on a multi-rule stylesheet keeps its positions in the source and
  // updates cleanly.
  constexpr std::string_view kMultiRuleSvg =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style id="s">rect { fill: red; } circle { fill: green; }</style><rect id="r"/></svg>)";
  auto opened = source::SourceView::Open(kMultiRuleSvg, warnings);
  ASSERT_FALSE(opened.hasError());
  source::SourceView view = std::move(opened).result();
  SVGDocument& doc = view.document();
  auto style = doc.querySelector("#s")->cast<SVGStyleElement>();
  const std::size_t redPos = kMultiRuleSvg.find("red");
  ASSERT_NE(redPos, std::string_view::npos);
  const auto edit = view.applyEdit(source::SourceEdit{
      .start = redPos,
      .end = redPos + 3,
      .replacement = "blue",
      .expectedVersion = view.sourceVersion(),
  });
  EXPECT_TRUE(edit.accepted);
  EXPECT_THAT(edit.diagnostic, testing::Eq(std::nullopt));
  const auto& sheet = style.entityHandle().get<components::StylesheetComponent>();
  EXPECT_EQ(sheet.stylesheet.rules().size(), 2u);
  EXPECT_THAT(RuleTexts(view.sourceText(), sheet,
                        components::FindStylesheetPositions(*style.entityHandle().registry(),
                                                            style.entityHandle().entity(), sheet)),
              testing::ElementsAre("rect { fill: blue; }", "circle { fill: green; }"));
  EXPECT_EQ(doc.querySelector("#r")->getComputedStyle().fill.get(),
            PaintServer(PaintServer::Solid(css::Color(css::RGBA(0, 0, 0xFF, 0xFF)))));
}

/// The text has as many bytes as its value, but one reference is longer than what it stands for,
/// and the other one is shorter.
TEST(SVGStyleElementTests, RuleInTextWithReferencesHasNoPosition) {
  constexpr std::string_view kSource =
      R"(<!DOCTYPE svg [<!ENTITY e "purple">]><svg xmlns="http://www.w3.org/2000/svg">)"
      R"(<style>rect{fill:&e;}/*&lt;*/</style><rect/></svg>)";
  const auto ruleTexts = [&](SVGDocument& document) {
    const SVGElement style = document.querySelector("style").value();
    const auto& sheet = style.entityHandle().get<components::StylesheetComponent>();
    EXPECT_THAT(sheet.text, testing::Eq("rect{fill:purple}/*<*/"));
    return RuleTexts(kSource, sheet,
                     components::FindStylesheetPositions(*style.entityHandle().registry(),
                                                         style.entityHandle().entity(), sheet));
  };
  ParseWarningSink warnings;
  auto parsed = parser::SVGParser::ParseSVG(kSource, warnings);
  ASSERT_FALSE(parsed.hasError());
  EXPECT_THAT(ruleTexts(parsed.result()), testing::ElementsAre("none"));

  auto opened = source::SourceView::Open(kSource, warnings);
  ASSERT_FALSE(opened.hasError());
  EXPECT_THAT(ruleTexts(opened.result().document()), testing::ElementsAre("none"));
}

TEST(SVGStyleElementTests, CloneOverStylesheetBudgetOmitsChildNodesAndSource) {
  // INVARIANT: Parsing CSS needs room for 512 times its size. The attributes of the document need
  // about 3 KiB and each of the style sheets 6 KiB, so there is room for the first one only.
  source::SourceView::Options options;
  options.parseOptions.maximumParsedPayloadSize = 9100;
  for (const std::string_view styleBody : {".a{fill:red}", "<![CDATA[.a{fill:red}]]>"}) {
    SCOPED_TRACE(styleBody);
    const std::string svg = R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="q"><style id="x">)" +
                            std::string(styleBody) + R"(</style></g><g id="t"/></svg>)";
    ParseWarningSink warnings;
    auto opened = source::SourceView::Open(svg, warnings, options);
    ASSERT_FALSE(opened.hasError());
    source::SourceView view = std::move(opened.result());
    SVGDocument& document = view.document();

    auto original = document.querySelector("#x")->cast<SVGStyleElement>();
    ASSERT_EQ(original.contents(), RcString(".a{fill:red}"));
    SVGElement target = document.querySelector("#t").value();
    SVGElement clone = original.cloneNode(true);
    ASSERT_THAT(clone.setAttribute("id", "y"), Succeeds());
    ASSERT_THAT(target.appendChild(clone), Succeeds());

    const auto cloneXml = xml::XMLNode::TryCast(clone.entityHandle());
    ASSERT_THAT(cloneXml, testing::Ne(std::nullopt));
    EXPECT_THAT(cloneXml->firstChild(), testing::Eq(std::nullopt));
    EXPECT_EQ(clone.textContent(), RcString());
    EXPECT_EQ(clone.cast<SVGStyleElement>().contents(), RcString());
    EXPECT_THAT(clone.entityHandle().get<components::StylesheetComponent>().stylesheet.rules(),
                testing::IsEmpty());
    EXPECT_THAT(view.sourceText(), testing::HasSubstr(R"(<style id="y"/>)"));
    EXPECT_EQ(original.contents(), RcString(".a{fill:red}"));
  }

  // Control at the default limit: child node, one rule, and source are kept.
  {
    ParseWarningSink warnings;
    auto opened = source::SourceView::Open(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="q"><style id="x">.a{fill:red}</style></g><g id="t"/></svg>)",
        warnings);
    ASSERT_FALSE(opened.hasError());
    source::SourceView view = std::move(opened.result());
    SVGDocument& document = view.document();
    SVGElement clone = document.querySelector("#x")->cloneNode(true);
    ASSERT_THAT(clone.setAttribute("id", "y"), Succeeds());
    ASSERT_THAT(document.querySelector("#t")->appendChild(clone), Succeeds());

    const auto cloneXml = xml::XMLNode::TryCast(clone.entityHandle());
    ASSERT_THAT(cloneXml, testing::Ne(std::nullopt));
    EXPECT_THAT(cloneXml->firstChild(), testing::Ne(std::nullopt));
    EXPECT_EQ(clone.entityHandle().get<components::StylesheetComponent>().stylesheet.rules().size(),
              1u);
    EXPECT_THAT(view.sourceText(), testing::HasSubstr(R"(<style id="y">.a{fill:red}</style>)"));
  }

  // Control for non-CSS type="text/x": node and source are kept.
  {
    ParseWarningSink warnings;
    auto opened = source::SourceView::Open(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><g id="q"><style id="x" type="text/x">.a{fill:red}</style></g><g id="t"/></svg>)",
        warnings);
    ASSERT_FALSE(opened.hasError());
    source::SourceView view = std::move(opened.result());
    SVGDocument& document = view.document();
    SVGElement clone = document.querySelector("#x")->cloneNode(true);
    ASSERT_THAT(clone.setAttribute("id", "y"), Succeeds());
    ASSERT_THAT(document.querySelector("#t")->appendChild(clone), Succeeds());

    const auto cloneXml = xml::XMLNode::TryCast(clone.entityHandle());
    ASSERT_THAT(cloneXml, testing::Ne(std::nullopt));
    EXPECT_THAT(cloneXml->firstChild(), testing::Ne(std::nullopt));
    EXPECT_THAT(view.sourceText(),
                testing::HasSubstr(R"(<style id="y" type="text/x">.a{fill:red}</style>)"));
  }
}

TEST(SVGStyleElementTests, RefusedDisabledStyleCloneKeepsDisabledState) {
  ParseWarningSink warnings;
  auto parsed = parser::SVGParser::ParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><style id="x">.a{opacity:0.25}</style></svg>)",
      warnings);
  ASSERT_FALSE(parsed.hasError());
  SVGDocument document = std::move(parsed.result());

  auto original = document.querySelector("#x")->cast<SVGStyleElement>();
  original.setDisabled(true);
  ASSERT_TRUE(original.disabled());

  auto& registry = document.registry();
  registry.ctx().erase<components::ParsedPayloadResourceBudget>();
  registry.ctx().emplace<components::ParsedPayloadResourceBudget>(
      components::ParsedPayloadResourceBudget::Limits{.maximumRetainedBytes = 16});

  SVGStyleElement clone = original.cloneNode(true).cast<SVGStyleElement>();
  EXPECT_EQ(clone.contents(), RcString());
  EXPECT_TRUE(clone.disabled());
}

TEST(SVGStyleElementTests, OversizedRuleDoesNotShowAnElementThatAnEarlierRuleHides) {
  // One CSS rule holds at most 16384 component values, and this one has more.
  std::string oversizedRule = ".unused { x-values:";
  for (int i = 0; i < 10'000; ++i) {
    oversizedRule += " v";
  }
  oversizedRule += "; }";

  for (const std::string& lastRule : {std::string(), oversizedRule}) {
    SCOPED_TRACE(lastRule.empty() ? "control" : "with the oversized rule");
    ParseWarningSink warnings;
    auto parsed = parser::SVGParser::ParseSVG(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><style>
             rect { fill: green; }
             #hidden { display: none; })" +
            lastRule + R"(</style><rect id="hidden" width="10" height="10"/></svg>)",
        warnings);
    ASSERT_FALSE(parsed.hasError());
    SVGDocument document = std::move(parsed.result());
    auto hidden = document.querySelector("#hidden");
    ASSERT_THAT(hidden, testing::Ne(std::nullopt));
    EXPECT_THAT(hidden->getComputedStyle().display.get(), testing::Optional(Display::None));
  }
}

}  // namespace
}  // namespace donner::svg
