#include "donner/svg/parser/SVGParser.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <functional>
#include <numeric>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/ThreadingConfig.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/base/tests/StackUseTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLNode.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/base/xml/components/XMLDocumentContext.h"
#include "donner/base/xml/components/XMLNamespaceContext.h"
#include "donner/svg/SVGAElement.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGImageElement.h"
#include "donner/svg/SVGLinearGradientElement.h"
#include "donner/svg/SVGTSpanElement.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/SVGTextPathElement.h"
#include "donner/svg/SVGUseElement.h"
#include "donner/svg/components/DescriptiveTextComponent.h"
#include "donner/svg/components/ParsedPayloadResourceBudget.h"
#include "donner/svg/components/StylesheetComponent.h"
#include "donner/svg/components/filter/FilterPrimitiveComponent.h"
#include "donner/svg/components/layout/TransformComponent.h"
#include "donner/svg/components/resources/ImageComponent.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/components/style/StyleComponent.h"
#include "donner/svg/components/text/TextComponent.h"
#include "donner/svg/renderer/RendererUtils.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/tests/ParserTestUtils.h"

using testing::AllOf;
using testing::ElementsAre;

MATCHER_P3(ParseWarningIs, line, offset, errorMessageMatcher, "") {
  if (arg.range.start.lineInfo) {
    return testing::ExplainMatchResult(errorMessageMatcher, arg.reason, result_listener) &&
           arg.range.start.lineInfo->offsetOnLine == offset &&
           arg.range.start.lineInfo->line == line;
  }

  return testing::ExplainMatchResult(errorMessageMatcher, arg.reason, result_listener) &&
         line == 0 && arg.range.start.offset == offset;
}

// TODO: Add an ErrorHighlightsText matcher

namespace donner::svg::parser {

TEST(SVGParser, Simple) {
  const std::string_view simpleXml(
      R"(<svg id="svg1" viewBox="0 0 200 200" xmlns="http://www.w3.org/2000/svg">
          </svg>)");

  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseSVG(simpleXml, warnings), NoParseError());

  EXPECT_THAT(warnings.warnings(), ElementsAre());
}

TEST(SVGParser, RawInputMetadataAcceptanceRequiresValidUtf8XmlCharacters) {
  const std::array<std::pair<std::string, bool>, 10> values{{{"ASCII", true},
                                                             {"\xC3\xA9\xF0\x9F\x99\x82", true},
                                                             {"\x80", false},
                                                             {"\xC0\xAF", false},
                                                             {"\xE2\x82", false},
                                                             {"\xED\xA0\x80", false},
                                                             {"\xF4\x90\x80\x80", false},
                                                             {"\x0B", false},
                                                             {"\xEF\xBF\xBE", false},
                                                             {std::string(1, '\0'), false}}};
  for (size_t index = 0; index < values.size(); ++index) {
    SCOPED_TRACE(index);
    const auto& [value, accepted] = values[index];
    ParseWarningSink warnings;
    const auto result = SVGParser::ParseSVG(
        "<svg xmlns='http://www.w3.org/2000/svg'><metadata>" + value + "</metadata></svg>",
        warnings);
    EXPECT_EQ(result.hasResult(), accepted);
    EXPECT_EQ(result.hasError(), !accepted);
  }
}

TEST(SVGParser, Svgz) {
  // gzip-compressed "<svg xmlns='http://www.w3.org/2000/svg'></svg>"
  static const uint8_t kGzipData[] = {
      0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x03, 0xb3, 0x29, 0x2e,
      0x4b, 0x57, 0xa8, 0xc8, 0xcd, 0xc9, 0x2b, 0xb6, 0x55, 0xcf, 0x28, 0x29, 0x29,
      0xb0, 0xd2, 0xd7, 0x2f, 0x2f, 0x2f, 0xd7, 0x2b, 0x37, 0xd6, 0xcb, 0x2f, 0x4a,
      0xd7, 0x37, 0x32, 0x30, 0x30, 0xd0, 0x07, 0xaa, 0x50, 0xb7, 0xb3, 0x01, 0x51,
      0x76, 0x00, 0xf7, 0xa3, 0x84, 0x65, 0x2e, 0x00, 0x00, 0x00};
  const std::string_view gzipStr(reinterpret_cast<const char*>(kGzipData), sizeof(kGzipData));

  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseSVG(gzipStr, warnings), NoParseError());

  EXPECT_THAT(warnings.warnings(), ElementsAre());
}

TEST(SVGParser, RejectsInputLargerThanConfiguredLimit) {
  SVGParser::Options options;
  options.maximumInputSize = 64;

  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseSVG(std::string(65, ' '), warnings, options),
              ParseErrorIs(testing::HasSubstr("maximum input size")));
}

TEST(SVGParser, RejectsSvgzWhoseExpandedSizeExceedsConfiguredLimit) {
  // 128 repeated 'A' bytes compressed with gzip -n. The compressed input is 24 bytes.
  static const uint8_t kGzipData[] = {
      0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x73, 0x74,
      0x1c, 0x58, 0x00, 0x00, 0xde, 0x8a, 0x18, 0x04, 0x80, 0x00, 0x00, 0x00,
  };
  SVGParser::Options options;
  options.maximumInputSize = 64;

  ParseWarningSink warnings;
  const std::string_view gzipStr(reinterpret_cast<const char*>(kGzipData), sizeof(kGzipData));
  EXPECT_THAT(SVGParser::ParseSVG(gzipStr, warnings, options),
              ParseErrorIs(testing::HasSubstr("maximum decompressed size")));
}

TEST(SVGParser, WithoutNamespace) {
  const std::string_view simpleXml("<svg></svg>");

  ParseWarningSink warnings;
  EXPECT_THAT(
      SVGParser::ParseSVG(simpleXml, warnings),
      ParseErrorIs("<svg> has an empty namespace URI. Expected 'http://www.w3.org/2000/svg'"));

  EXPECT_THAT(warnings.warnings(), ElementsAre());
}

TEST(SVGParser, WithoutNamespaceInline) {
  const std::string_view simpleXml("<svg></svg>");

  SVGParser::Options options;
  options.parseAsInlineSVG = true;

  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseSVG(simpleXml, warnings, options), NoParseError());

  EXPECT_THAT(warnings.warnings(), ElementsAre());
}

TEST(SVGParser, Style) {
  const std::string_view simpleXml(
      R"(<svg id="svg1" viewBox="0 0 200 200" xmlns="http://www.w3.org/2000/svg">
           <rect x="5" y="5" width="90" height="90" stroke="red" />
           <rect x="10" y="10" width="80" height="80" fill="green" />
         </svg>)");

  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseSVG(simpleXml, warnings), NoParseError());

  EXPECT_THAT(warnings.warnings(), ElementsAre());
}

// Imports that are diagnosed and ignored at parse time (here, ones with an invalid condition)
// report their warnings at the import's position in the SVG document source.
constexpr std::string_view kIgnoredImport =
    "Invalid CSS @import supports() condition; this import is ignored";

TEST(SVGParser, CssImportWarningUsesDocumentSourceOffset) {
  const std::string source =
      "<svg xmlns='http://www.w3.org/2000/svg'><style>\n "
      "@import 'hidden.css' supports(!); rect { fill: green; }</style><rect/></svg>";
  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseSVG(source, warnings), NoParseError());
  ASSERT_THAT(warnings.warnings(), testing::SizeIs(1));
  EXPECT_THAT(warnings.warnings()[0].severity, testing::Eq(DiagnosticSeverity::Warning));
  EXPECT_THAT(warnings.warnings()[0].reason, testing::Eq(kIgnoredImport));
  EXPECT_THAT(warnings.warnings()[0].range.start.offset, testing::Eq(source.find("@import")));
  EXPECT_THAT(warnings.warnings()[0], ParseWarningIs(2, 1, testing::Eq(kIgnoredImport)));
}

TEST(SVGParser, CssImportWarningsMapTextCdataAndSplitKeywords) {
  const std::array<std::string_view, 4> bodies = {
      "  @import 'hidden.css' supports(!); rect { fill: green; }",
      "<![CDATA[@import 'hidden.css' supports(!); rect { fill: green; }]]>",
      " \n <![CDATA[@import 'hidden.css' supports(!); rect { fill: green; }]]>",
      "  @<![CDATA[import 'hidden.css' supports(!); rect { fill: green; }]]>"};
  for (const std::string_view body : bodies) {
    SCOPED_TRACE(body);
    const std::string source = "<svg xmlns='http://www.w3.org/2000/svg'><style>" +
                               std::string(body) + "</style><rect/></svg>";
    ParseWarningSink warnings;
    EXPECT_THAT(SVGParser::ParseSVG(source, warnings), NoParseError());
    ASSERT_THAT(warnings.warnings(), testing::SizeIs(1));
    EXPECT_THAT(warnings.warnings().front().range.start.offset, testing::Eq(source.find('@')));
    EXPECT_THAT(warnings.warnings().front().range.end.offset, testing::Eq(source.find('@')));
  }
}

TEST(SVGParser, CssImportSourceOffsetCountsUtf8Bytes) {
  const std::string source =
      "<svg xmlns='http://www.w3.org/2000/svg'><style>/* \xc3\xa9 */ @import 'hidden.css' "
      "supports(!);"
      "rect { fill: green; }</style><rect/></svg>";
  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseSVG(source, warnings), NoParseError());
  ASSERT_THAT(warnings.warnings(), testing::SizeIs(1));
  EXPECT_THAT(warnings.warnings().front().range.start.offset, testing::Eq(source.find("@import")));
  EXPECT_THAT(
      warnings.warnings().front(),
      ParseWarningIs(1, source.find("@import"), testing::HasSubstr("supports() condition")));
}

TEST(SVGParser, SourceLessCssImportWarningKeepsCssLocalOffset) {
  xml::XMLDocument xmlDocument;
  auto svg = xml::XMLNode::CreateElementNode(xmlDocument, "svg");
  svg.setAttribute("xmlns", "http://www.w3.org/2000/svg");
  xmlDocument.root().appendChild(svg);
  auto style = xml::XMLNode::CreateElementNode(xmlDocument, "style");
  svg.appendChild(style);
  auto data = xml::XMLNode::CreateDataNode(xmlDocument, "  @import 'hidden.css' supports(!);");
  style.appendChild(data);
  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseXMLDocument(std::move(xmlDocument), warnings), NoParseError());
  ASSERT_THAT(warnings.warnings(), testing::SizeIs(1));
  EXPECT_THAT(warnings.warnings().front().range.start.offset, testing::Eq(2u));
  EXPECT_THAT(warnings.warnings().front().range.start.lineInfo, testing::Eq(std::nullopt));
}

TEST(SVGParser, CssImportAfterUnmappedChunkBoundaryKeepsCssLocalOffset) {
  // The entity makes the second chunk's source length differ from its decoded value, so only the
  // CDATA chunk is mapped. The import starts exactly where that mapped chunk ends, which is not
  // the end of the stylesheet, so it must not be mapped to the end of the CDATA content.
  const std::string source =
      "<svg xmlns='http://www.w3.org/2000/svg'><style><![CDATA[/*x*/]]>@import 'hidden.css' "
      "supports(!); "
      "/* &amp; */</style><rect/></svg>";
  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseSVG(source, warnings), NoParseError());
  ASSERT_THAT(warnings.warnings(), testing::SizeIs(1));
  EXPECT_THAT(warnings.warnings().front().range.start.offset,
              testing::Eq(std::string_view("/*x*/").size()));
  EXPECT_THAT(warnings.warnings().front().range.start.lineInfo, testing::Eq(std::nullopt));
}

TEST(SVGParser, StylesheetPointMappingUsesSegmentEndOnlyAtStylesheetEnd) {
  components::StylesheetSourceMap trailingUnmapped;
  trailingUnmapped.addSegment(0, 3, FileOffset::Offset(100));
  trailingUnmapped.setCssLength(10);
  EXPECT_THAT(trailingUnmapped.mapPointToDocumentSource(FileOffset::Offset(3)),
              testing::Eq(std::nullopt));

  components::StylesheetSourceMap fullyMapped;
  fullyMapped.addSegment(0, 3, FileOffset::Offset(100));
  fullyMapped.setCssLength(3);
  EXPECT_THAT(fullyMapped.mapPointToDocumentSource(FileOffset::Offset(3)),
              testing::Eq(FileOffset::Offset(103)));
}

TEST(SVGParser, CssImportWarningRefusalFlagsSurviveSourceMapping) {
  std::string source = "<svg xmlns='http://www.w3.org/2000/svg'><style>";
  for (std::size_t i = 0; i <= ParseWarningSink::kMaximumWarnings; ++i) {
    source += "@import 'hidden.css' supports(!);";
  }
  source += "rect { fill: green; }</style><rect/></svg>";
  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseSVG(source, warnings), NoParseError());
  EXPECT_THAT(warnings.warnings(), testing::SizeIs(ParseWarningSink::kMaximumWarnings));
  EXPECT_THAT(warnings.resourceLimitExceeded(), testing::IsTrue());
  EXPECT_LE(warnings.warningBytes(), ParseWarningSink::kMaximumWarningBytes);
}

TEST(SVGParser, CssImportDiagnosticsDoNotBypassStylesheetPayloadAdmission) {
  constexpr std::string_view source =
      "<svg xmlns='http://www.w3.org/2000/svg'><style>"
      "@import 'hidden.css' supports(!); rect { fill: green; }</style></svg>";
  SVGParser::Options options;
  options.maximumParsedPayloadSize = 4096;
  ParseWarningSink warnings;
  auto result = SVGParser::ParseSVG(source, warnings, options);
  ASSERT_THAT(result, NoParseError());
  const auto* budget =
      result.result().registry().ctx().find<components::ParsedPayloadResourceBudget>();
  ASSERT_THAT(budget, testing::NotNull());
  EXPECT_THAT(budget->securityStats().rejected, testing::IsTrue());
  EXPECT_THAT(warnings.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("parsed-payload budget"))));
  EXPECT_THAT(warnings.resourceLimitExceeded(), testing::IsFalse());
}

/// Parse an SVG with \p sheetCount style elements that each contain \p css, with a budget of 64 KiB
/// for parsed values.
ParseResult<SVGDocument> ParseEqualStylesheets(std::size_t sheetCount, std::string_view css) {
  std::string source = "<svg xmlns='http://www.w3.org/2000/svg'>";
  for (std::size_t i = 0; i < sheetCount; ++i) {
    source.append("<style>").append(css).append("</style>");
  }
  source += "</svg>";

  SVGParser::Options options;
  options.maximumParsedPayloadSize = 64 * 1024;
  ParseWarningSink warnings;
  return SVGParser::ParseSVG(source, warnings, options);
}

/// The bytes reserved for the style sheet of each child of the root, or 0 without a reservation.
/// Also checks that exactly the children with a style sheet in use have bytes.
std::vector<std::size_t> StylesheetBytesOfChildren(SVGDocument& document) {
  const auto& budget = document.registry().ctx().get<components::ParsedPayloadResourceBudget>();
  std::vector<std::size_t> result;
  for (std::optional<SVGElement> child = document.svgElement().firstChild(); child.has_value();
       child = child->nextSibling()) {
    const EntityHandle handle = child->entityHandle();
    result.push_back(budget.reservedBytes(
        handle.entity(), components::ParsedPayloadResourceBudget::Category::Stylesheet));
    EXPECT_THAT(result.back() != 0, testing::Eq(handle.all_of<components::StylesheetComponent>()))
        << "style element " << result.size() - 1;
  }
  return result;
}

TEST(SVGParser, StylesheetsThatAreAllTooLargeToReadHaveNoBytes) {
  std::string css;
  for (std::size_t i = 0; i < 16; ++i) {
    css.append("rect{stroke-dasharray:0 0 0 0}");
  }
  // The room that reading one of these sheets needs is larger than the whole budget.
  ASSERT_THAT(components::ParsedPayloadResourceBudget::estimateStylesheetPreflightBytes(css.size(),
                                                                                        css.size()),
              testing::Optional(testing::Gt(std::size_t{64 * 1024})));

  auto result = ParseEqualStylesheets(16, css);
  ASSERT_THAT(result, NoParseError());
  SVGDocument document = std::move(result).result();
  const auto& stats =
      document.registry().ctx().get<components::ParsedPayloadResourceBudget>().securityStats();

  EXPECT_THAT(stats.rejected, testing::IsTrue());
  EXPECT_THAT(stats.retainedBytes, testing::Le(std::size_t{64 * 1024}));
  EXPECT_THAT(stats.stylesheetBytes, testing::Eq(0u)) << "a sheet that is not in use has bytes";
  EXPECT_THAT(StylesheetBytesOfChildren(document),
              AllOf(testing::SizeIs(16), testing::Each(testing::Eq(0u))));
}

TEST(SVGParser, FirstStylesheetsAreUsedUntilTheBudgetIsFull) {
  constexpr std::size_t kSheetCount = 256;
  auto result = ParseEqualStylesheets(kSheetCount, "rect{stroke-dasharray:0 0 0 0}");
  ASSERT_THAT(result, NoParseError());
  SVGDocument document = std::move(result).result();
  const auto& stats =
      document.registry().ctx().get<components::ParsedPayloadResourceBudget>().securityStats();

  EXPECT_THAT(stats.rejected, testing::IsTrue());
  EXPECT_THAT(stats.retainedBytes, testing::Le(std::size_t{64 * 1024}));
  EXPECT_THAT(stats.stylesheetBytes, testing::Gt(0u)) << "no sheet is in use";

  const std::vector<std::size_t> bytes = StylesheetBytesOfChildren(document);
  ASSERT_THAT(bytes, testing::SizeIs(kSheetCount));
  EXPECT_THAT(bytes.front(), testing::Gt(0u));
  EXPECT_THAT(bytes.back(), testing::Eq(0u));
  EXPECT_THAT(bytes, testing::WhenSortedBy(std::greater<>(), testing::ElementsAreArray(bytes)))
      << "a sheet is in use behind one that found no room";
  EXPECT_THAT(std::accumulate(bytes.begin(), bytes.end(), std::size_t{0}),
              testing::Eq(stats.stylesheetBytes));
}

TEST(SVGParser, ExpandedMaskLayersAreChargedToParsedPayloadBudget) {
  std::string compactLayers;
  for (std::size_t i = 0; i < 64; ++i) {
    if (i > 0) {
      compactLayers += ",";
    }
    compactLayers += "0";
  }

  std::string source = "<svg xmlns='http://www.w3.org/2000/svg'>";
  for (int i = 0; i < 6; ++i) {
    source += "<rect id='r" + std::to_string(i) + "' mask='" + compactLayers + "'/>";
  }
  source += "</svg>";

  // One 64-layer `mask="0,...,0"` attribute is estimated at ~8.5 KiB from authored text and
  // expands into 8 typed vectors retaining ~20 KiB. Under a 40 KiB parsed-payload budget, at most
  // one expanded element fits and subsequent elements must be rejected without retaining vectors.
  SVGParser::Options options;
  options.maximumParsedPayloadSize = 40 * 1024;
  ParseWarningSink warnings;
  auto result = SVGParser::ParseSVG(source, warnings, options);
  ASSERT_THAT(result, NoParseError());

  Registry& registry = result.result().registry();
  const auto* budget = registry.ctx().find<components::ParsedPayloadResourceBudget>();
  ASSERT_THAT(budget, testing::NotNull());
  EXPECT_THAT(budget->securityStats().rejected, testing::IsTrue());
  EXPECT_LE(budget->securityStats().retainedBytes, options.maximumParsedPayloadSize);

  std::size_t totalRetainedComplexBytes = 0;
  std::size_t elementsWithMask = 0;
  for (auto entity : registry.view<components::StyleComponent>()) {
    const auto& style = registry.get<components::StyleComponent>(entity);
    totalRetainedComplexBytes += style.complexPropertyBytes();
    if (style.properties().maskImage.getStoredValue() != nullptr) {
      ++elementsWithMask;
    }
  }
  EXPECT_EQ(elementsWithMask, 1u);
  EXPECT_LE(totalRetainedComplexBytes, options.maximumParsedPayloadSize);
}

TEST(SVGParser, RejectedUpdateStyleRestoresStyleAttributeAndSubsequentMerges) {
  std::string compactLayers;
  for (std::size_t i = 0; i < 64; ++i) {
    if (i > 0) {
      compactLayers += ",";
    }
    compactLayers += "0";
  }

  SVGParser::Options options;
  options.maximumParsedPayloadSize = 16 * 1024;
  ParseWarningSink warnings;
  auto result = SVGParser::ParseSVG(
      "<svg xmlns='http://www.w3.org/2000/svg'><rect id='r' style='fill: red'/></svg>", warnings,
      options);
  ASSERT_THAT(result, NoParseError());

  auto rect = result.result().querySelector("#r");
  ASSERT_THAT(rect, testing::Optional(testing::_));

  // Expanding 64 mask layers requires ~20 KiB > 16 KiB budget and must roll back both
  // StyleComponent and the `style` attribute so subsequent merges do not see the rejected mask.
  rect->updateStyle("mask: " + compactLayers);
  EXPECT_THAT(rect->getAttribute("style"), testing::Optional(testing::Eq("fill: red")));
  EXPECT_THAT(rect->specifiedStyle(), testing::NotNull());
  EXPECT_THAT(rect->specifiedStyle()->maskImage.get(), testing::Eq(std::nullopt));

  rect->updateStyle("opacity: 0.5");
  const auto mergedStyle = rect->getAttribute("style");
  ASSERT_THAT(mergedStyle, testing::Optional(testing::_));
  EXPECT_THAT(std::string_view(*mergedStyle), testing::HasSubstr("fill: red"));
  EXPECT_THAT(std::string_view(*mergedStyle), testing::HasSubstr("opacity: 0.5"));
  EXPECT_THAT(std::string_view(*mergedStyle), testing::Not(testing::HasSubstr("mask")));
  EXPECT_THAT(rect->specifiedStyle()->maskImage.get(), testing::Eq(std::nullopt));
  EXPECT_THAT(rect->specifiedStyle()->opacity.get(), testing::Optional(testing::DoubleEq(0.5)));
}

TEST(SVGParser, ExpandedMaskPayloadReservationSurvivesUnrelatedAttributeEdits) {
  std::string compactLayers;
  for (std::size_t i = 0; i < 64; ++i) {
    if (i > 0) {
      compactLayers += ",";
    }
    compactLayers += "0";
  }

  const std::string source = "<svg xmlns='http://www.w3.org/2000/svg'><rect id='r0' mask='" +
                             compactLayers + "'/><rect id='r1'/></svg>";
  SVGParser::Options options;
  options.maximumParsedPayloadSize = 40 * 1024;
  ParseWarningSink warnings;
  auto parsed = SVGParser::ParseSVG(source, warnings, options);
  ASSERT_THAT(parsed, NoParseError());
  SVGDocument document = std::move(parsed).result();

  auto r0 = document.querySelector("#r0");
  auto r1 = document.querySelector("#r1");
  ASSERT_THAT(r0, testing::Optional(testing::_));
  ASSERT_THAT(r1, testing::Optional(testing::_));

  const auto* budget = document.registry().ctx().find<components::ParsedPayloadResourceBudget>();
  ASSERT_THAT(budget, testing::NotNull());
  constexpr auto kStylePayload = components::ParsedPayloadResourceBudget::Category::StylePayload;
  const std::size_t stylePayloadBefore =
      budget->reservedBytes(r0->entityHandle().entity(), kStylePayload);
  EXPECT_GT(stylePayloadBefore, 0u);
  const std::size_t retainedBefore = budget->securityStats().retainedBytes;

  // Editing an unrelated attribute replaces Category::Attribute but must keep
  // Category::StylePayload intact so the document budget still enforces the expanded mask vectors.
  const xml::ApplySourceEditResult renameEdit =
      document.setElementAttribute(*r0, xml::XMLQualifiedNameRef("id"), "r0-renamed");
  EXPECT_TRUE(renameEdit.applied);
  EXPECT_THAT(renameEdit.diagnostic, testing::Eq(std::nullopt));
  EXPECT_EQ(budget->reservedBytes(r0->entityHandle().entity(), kStylePayload), stylePayloadBefore);
  EXPECT_GE(budget->securityStats().retainedBytes, retainedBefore);

  // With #r0 still retaining its expanded mask vectors, adding a second 64-layer mask on #r1 must
  // still be rejected by the parsed-payload budget.
  const xml::ApplySourceEditResult rejectedMaskEdit =
      document.setElementAttribute(*r1, xml::XMLQualifiedNameRef("mask"), compactLayers);
  EXPECT_FALSE(rejectedMaskEdit.applied);
  EXPECT_THAT(rejectedMaskEdit.diagnostic,
              testing::Optional(ParseErrorIs(testing::HasSubstr("parsed-payload budget"))));
  EXPECT_THAT(budget->securityStats().rejected, testing::IsTrue());
  EXPECT_LE(budget->securityStats().retainedBytes, options.maximumParsedPayloadSize);
  if (const auto* r1Style = r1->specifiedStyle()) {
    EXPECT_THAT(r1Style->maskImage.get(), testing::Eq(std::nullopt));
  }

  // Removing `mask` on #r0 releases its StylePayload reservation so #r1 can now fit within budget.
  const xml::ApplySourceEditResult removeEdit =
      document.removeElementAttribute(*r0, xml::XMLQualifiedNameRef("mask"));
  EXPECT_TRUE(removeEdit.applied);
  EXPECT_THAT(removeEdit.diagnostic, testing::Eq(std::nullopt));
  EXPECT_EQ(budget->reservedBytes(r0->entityHandle().entity(), kStylePayload), 0u);
  EXPECT_LT(budget->securityStats().retainedBytes, retainedBefore);

  const xml::ApplySourceEditResult retryEdit =
      document.setElementAttribute(*r1, xml::XMLQualifiedNameRef("mask"), compactLayers);
  EXPECT_TRUE(retryEdit.applied);
  EXPECT_THAT(retryEdit.diagnostic, testing::Eq(std::nullopt));
  EXPECT_GT(budget->reservedBytes(r1->entityHandle().entity(), kStylePayload), 0u);
  ASSERT_THAT(r1->specifiedStyle(), testing::NotNull());
  EXPECT_THAT(r1->specifiedStyle()->maskImage.getStoredValue(), testing::NotNull());
}

TEST(SVGParser, RejectedSetStyleAttributePreservesSourceAttributeAndComputedStyle) {
  std::string compactLayers;
  for (std::size_t i = 0; i < 64; ++i) {
    if (i > 0) {
      compactLayers += ",";
    }
    compactLayers += "0";
  }

  SVGParser::Options options;
  options.maximumParsedPayloadSize = 16 * 1024;
  ParseWarningSink warnings;
  source::SourceView::Options viewOptions;
  viewOptions.parseOptions = options;
  auto parsed = source::SourceView::Open(
      "<svg xmlns='http://www.w3.org/2000/svg'><rect id='r' style='fill: red'/></svg>", warnings,
      viewOptions);
  ASSERT_THAT(parsed, NoParseError());
  source::SourceView view = std::move(parsed).result();
  SVGDocument& document = view.document();
  const std::string sourceBefore(view.sourceText());

  auto rect = document.querySelector("#r");
  ASSERT_THAT(rect, testing::Optional(testing::_));

  // Replacing `style` with a compact 64-layer mask passes the authored-byte check (~8.5 KiB) but
  // exceeds the 16 KiB budget once expanded (~20 KiB). Refusal must prevent XML source mutation
  // and keep `getAttribute("style")`, `specifiedStyle()`, and XML source consistent.
  const xml::ApplySourceEditResult rejectedEdit = document.setElementAttribute(
      *rect, xml::XMLQualifiedNameRef("style"), "mask: " + compactLayers);
  EXPECT_FALSE(rejectedEdit.applied);
  EXPECT_THAT(rejectedEdit.diagnostic,
              testing::Optional(ParseErrorIs(testing::HasSubstr("parsed-payload budget"))));
  EXPECT_EQ(view.sourceText(), sourceBefore);
  EXPECT_THAT(rect->getAttribute("style"), testing::Optional(testing::Eq("fill: red")));
  ASSERT_THAT(rect->specifiedStyle(), testing::NotNull());
  EXPECT_THAT(rect->specifiedStyle()->maskImage.get(), testing::Eq(std::nullopt));
}

TEST(SVGParser, ReplacingExpandedMaskWithLongerOrdinaryStyleSucceedsNearBudget) {
  std::string compactLayers;
  for (std::size_t i = 0; i < 64; ++i) {
    if (i > 0) {
      compactLayers += ",";
    }
    compactLayers += "0";
  }

  const std::string source =
      "<svg xmlns='http://www.w3.org/2000/svg'><rect id='r' style='mask:" + compactLayers +
      "'/></svg>";
  SVGParser::Options options;
  options.maximumParsedPayloadSize = 36 * 1024;
  ParseWarningSink warnings;
  auto parsed = SVGParser::ParseSVG(source, warnings, options);
  ASSERT_THAT(parsed, NoParseError());
  SVGDocument document = std::move(parsed).result();

  auto rect = document.querySelector("#r");
  ASSERT_THAT(rect, testing::Optional(testing::_));
  const auto* budget = document.registry().ctx().find<components::ParsedPayloadResourceBudget>();
  ASSERT_THAT(budget, testing::NotNull());
  constexpr auto kStylePayload = components::ParsedPayloadResourceBudget::Category::StylePayload;
  ASSERT_GT(budget->reservedBytes(rect->entityHandle().entity(), kStylePayload), 0u);
  const std::size_t retainedBefore = budget->securityStats().retainedBytes;

  // Build an ordinary style slightly longer than `mask:0,...,0` (so Category::Attribute grows by
  // ~8 KiB, which alone would exceed the 36 KiB ceiling while the old ~20 KiB StylePayload is
  // still reserved), yet frees ~12 KiB net once the expanded mask vectors are released.
  std::string longerOrdinaryStyle = "fill: green;";
  longerOrdinaryStyle.append(120, ' ');
  longerOrdinaryStyle += "opacity: 0.5;";
  const xml::ApplySourceEditResult replaceEdit =
      document.setElementAttribute(*rect, xml::XMLQualifiedNameRef("style"), longerOrdinaryStyle);
  EXPECT_TRUE(replaceEdit.applied);
  EXPECT_THAT(replaceEdit.diagnostic, testing::Eq(std::nullopt));
  EXPECT_EQ(budget->reservedBytes(rect->entityHandle().entity(), kStylePayload), 0u);
  EXPECT_LT(budget->securityStats().retainedBytes, retainedBefore);
  ASSERT_THAT(rect->specifiedStyle(), testing::NotNull());
  EXPECT_THAT(rect->specifiedStyle()->maskImage.get(), testing::Eq(std::nullopt));
  EXPECT_THAT(rect->specifiedStyle()->opacity.get(), testing::Optional(testing::DoubleEq(0.5)));
}

TEST(SVGParser, UpdateStyleAdmitsNetShrinkingMaskReplacementNearPayloadBudget) {
  // Attribute payload estimates charge 64 bytes per source byte plus 128 per attribute.
  // 512 spaces of padding put `<rect>`'s initial Attribute charge at 34,432 bytes (+2,112 for
  // `<svg xmlns=...>` = 36,544 bytes), leaving ~4.4 KiB under the 40 KiB budget.
  std::string longMask = "mask: ";
  longMask.append(512, ' ');
  longMask += "url(#m);";
  const std::string source =
      "<svg xmlns='http://www.w3.org/2000/svg'><rect id='r' style='" + longMask + "'/></svg>";

  SVGParser::Options options;
  options.maximumParsedPayloadSize = 40 * 1024;
  ParseWarningSink warnings;
  auto parsed = SVGParser::ParseSVG(source, warnings, options);
  ASSERT_THAT(parsed, NoParseError());
  SVGDocument document = std::move(parsed).result();

  auto rect = document.querySelector("#r");
  ASSERT_THAT(rect, testing::Optional(testing::_));
  const auto* budget = document.registry().ctx().find<components::ParsedPayloadResourceBudget>();
  ASSERT_THAT(budget, testing::NotNull());
  constexpr auto kStylePayload = components::ParsedPayloadResourceBudget::Category::StylePayload;
  const std::size_t retainedBefore = budget->securityStats().retainedBytes;
  ASSERT_LE(retainedBefore, options.maximumParsedPayloadSize);
  const std::size_t headroomBefore = options.maximumParsedPayloadSize - retainedBefore;
  const std::size_t styleBefore =
      budget->reservedBytes(rect->entityHandle().entity(), kStylePayload);

  // A compact 24-layer mask (197 authored bytes, ~13.4 KiB Attribute charge) grows StylePayload
  // (~6-8 KiB) past the ~4.4 KiB remaining headroom on its own, yet shrinks total retained bytes.
  std::string compactMultiLayerMask = "mask: ";
  for (int i = 0; i < 24; ++i) {
    if (i > 0) {
      compactMultiLayerMask += ",";
    }
    compactMultiLayerMask += "url(#m)";
  }
  rect->updateStyle(compactMultiLayerMask);

  ASSERT_THAT(rect->specifiedStyle(), testing::NotNull());
  EXPECT_THAT(rect->specifiedStyle()->maskImage.get(), testing::Optional(testing::SizeIs(24)));
  const std::size_t styleAfter =
      budget->reservedBytes(rect->entityHandle().entity(), kStylePayload);
  EXPECT_GT(styleAfter, styleBefore);
  EXPECT_GT(styleAfter, styleBefore + headroomBefore);
  EXPECT_LT(budget->securityStats().retainedBytes, retainedBefore);
}

TEST(SVGParser, RejectedSetTransformAttributeDoesNotMutateLiveTransform) {
  SVGParser::Options options;
  options.maximumParsedPayloadSize = 4096;
  ParseWarningSink warnings;
  source::SourceView::Options viewOptions;
  viewOptions.parseOptions = options;
  auto parsed = source::SourceView::Open(
      "<svg xmlns='http://www.w3.org/2000/svg'><rect id='r' transform='translate(5 0)'/></svg>",
      warnings, viewOptions);
  ASSERT_THAT(parsed, NoParseError());
  source::SourceView view = std::move(parsed).result();
  SVGDocument& document = view.document();
  const std::string sourceBefore(view.sourceText());

  auto rect = document.querySelector("#r");
  ASSERT_THAT(rect, testing::Optional(testing::_));
  const auto* transformBefore = rect->entityHandle().try_get<components::TransformComponent>();
  ASSERT_THAT(transformBefore, testing::NotNull());
  const std::optional<CssTransform> beforeCss = transformBefore->transform.get();
  ASSERT_THAT(beforeCss, testing::Optional(testing::_));
  const Transform2d expectedMatrix = beforeCss->compute(Box2d(), FontMetrics());

  // An oversized `transform` attribute exceeds the 4 KiB parsed-payload budget; preflight must
  // reject it without mutating the live TransformComponent.
  std::string oversizedTransform = "translate(99 0)";
  oversizedTransform.append(128, ' ');
  const xml::ApplySourceEditResult rejected = document.setElementAttribute(
      *rect, xml::XMLQualifiedNameRef("transform"), oversizedTransform);
  EXPECT_FALSE(rejected.applied);
  EXPECT_THAT(rejected.diagnostic,
              testing::Optional(ParseErrorIs(testing::HasSubstr("parsed-payload budget"))));
  EXPECT_EQ(view.sourceText(), sourceBefore);
  const auto* transformAfter = rect->entityHandle().try_get<components::TransformComponent>();
  ASSERT_THAT(transformAfter, testing::NotNull());
  const std::optional<CssTransform> afterCss = transformAfter->transform.get();
  ASSERT_THAT(afterCss, testing::Optional(testing::_));
  EXPECT_EQ(afterCss->compute(Box2d(), FontMetrics()), expectedMatrix);
}

TEST(SVGParser, StylesheetPointMappingDoesNotChangeExistingRangeEndSemantics) {
  components::StylesheetSourceMap map;
  map.addSegment(0, 3, FileOffset::Offset(100));
  map.addSegment(3, 10, FileOffset::Offset(300));
  EXPECT_THAT(map.mapPointToDocumentSource(FileOffset::Offset(3)),
              testing::Eq(FileOffset::Offset(300)));
  EXPECT_THAT(map.mapToDocumentSource(SourceRange{FileOffset::Offset(0), FileOffset::Offset(3)}),
              testing::Eq(SourceRange{FileOffset::Offset(100), FileOffset::Offset(103)}));
  EXPECT_THAT(map.mapToDocumentSource(SourceRange{FileOffset::Offset(3), FileOffset::Offset(5)}),
              testing::Eq(SourceRange{FileOffset::Offset(300), FileOffset::Offset(302)}));
}

TEST(SVGParser, StyleConcatenatesTextAndCDataAndIgnoresElementChildren) {
  const PaintServer kRed = PaintServer::Solid(css::Color(css::RGBA::RGB(255, 0, 0)));
  const std::string_view styleXml(
      R"(<svg xmlns="http://www.w3.org/2000/svg">
           <style>
             rect { fill:
             <![CDATA[red;]]>
             }
           </style>
           <rect width="9" height="9"/>
         </svg>)");
  ParseWarningSink warnings;
  auto styleResult = SVGParser::ParseSVG(styleXml, warnings);
  ASSERT_THAT(styleResult, NoParseError());
  EXPECT_THAT(warnings.warnings(), testing::IsEmpty());

  ParseWarningSink renderWarnings;
  RendererUtils::prepareDocumentForRendering(styleResult.result(), /*verbose*/ false,
                                             renderWarnings);
  const auto rect = styleResult.result().querySelector("rect");
  ASSERT_THAT(rect, testing::Optional(testing::_));
  EXPECT_THAT(rect->resolvedFillPaint(), testing::Optional(testing::Eq(kRed)));

  const std::string_view childElementXml(R"(<svg xmlns="http://www.w3.org/2000/svg">)"
                                         R"(<style>rect{fill:red}<g/></style>)"
                                         R"(<rect width="9" height="9"/></svg>)");
  ParseWarningSink childWarnings;
  auto childResult = SVGParser::ParseSVG(childElementXml, childWarnings);
  ASSERT_THAT(childResult, NoParseError());
  ASSERT_THAT(
      childWarnings.warnings(),
      ElementsAre(AllOf(testing::Field(&ParseDiagnostic::severity, DiagnosticSeverity::Warning),
                        ParseErrorIs("Unexpected <style> element contents, expected text or CDATA, "
                                     "found 'Element'"))));
  EXPECT_THAT(childWarnings.warnings()[0].range.start.offset,
              testing::Eq(childElementXml.find("<g/>")));

  const auto styleElement = childResult.result().querySelector("style");
  ASSERT_THAT(styleElement, testing::Optional(testing::_));
  EXPECT_THAT(styleElement->entityHandle().get<components::StylesheetComponent>().text,
              testing::Eq("rect{fill:red}"));

  ParseWarningSink childRenderWarnings;
  RendererUtils::prepareDocumentForRendering(childResult.result(), /*verbose*/ false,
                                             childRenderWarnings);
  const auto styledRect = childResult.result().querySelector("rect");
  ASSERT_THAT(styledRect, testing::Optional(testing::_));
  EXPECT_THAT(styledRect->resolvedFillPaint(), testing::Optional(testing::Eq(kRed)));
}

TEST(SVGParser, StyleIgnoresTextInsideSkippedChildElement) {
  const PaintServer kRed = PaintServer::Solid(css::Color(css::RGBA::RGB(255, 0, 0)));
  const std::string_view xml(R"(<svg xmlns="http://www.w3.org/2000/svg">)"
                             R"(<style>rect{fill:red}<g>rect{fill:blue}</g></style>)"
                             R"(<rect width="9" height="9"/></svg>)");
  ParseWarningSink warnings;
  auto result = SVGParser::ParseSVG(xml, warnings);
  ASSERT_THAT(result, NoParseError());
  EXPECT_THAT(
      warnings.warnings(),
      ElementsAre(AllOf(testing::Field(&ParseDiagnostic::severity, DiagnosticSeverity::Warning),
                        ParseErrorIs("Unexpected <style> element contents, expected text or CDATA, "
                                     "found 'Element'"))));

  const auto styleElement = result.result().querySelector("style");
  ASSERT_THAT(styleElement, testing::Optional(testing::_));
  EXPECT_THAT(styleElement->entityHandle().get<components::StylesheetComponent>().text,
              testing::Eq("rect{fill:red}"));

  ParseWarningSink renderWarnings;
  RendererUtils::prepareDocumentForRendering(result.result(), /*verbose*/ false, renderWarnings);
  const auto rect = result.result().querySelector("rect");
  ASSERT_THAT(rect, testing::Optional(testing::_));
  EXPECT_THAT(rect->resolvedFillPaint(), testing::Optional(testing::Eq(kRed)));
}

TEST(SVGParser, StyleSkipsCommentsSilentlyAndWarnsOnProcessingInstructions) {
  const std::string_view commentXml(R"(<svg xmlns="http://www.w3.org/2000/svg">)"
                                    R"(<style><!--ignored-->rect{fill:red}</style>)"
                                    R"(<rect width="9" height="9"/></svg>)");
  ParseWarningSink commentWarnings;
  auto commentResult = SVGParser::ParseSVG(commentXml, commentWarnings);
  ASSERT_THAT(commentResult, NoParseError());
  EXPECT_THAT(commentWarnings.warnings(), testing::IsEmpty());

  const std::string_view piXml(R"(<svg xmlns="http://www.w3.org/2000/svg">)"
                               R"(<style><?pi ignored?>rect{fill:red}</style>)"
                               R"(<rect width="9" height="9"/></svg>)");
  ParseWarningSink piWarnings;
  auto piResult = SVGParser::ParseSVG(piXml, piWarnings);
  ASSERT_THAT(piResult, NoParseError());
  EXPECT_THAT(
      piWarnings.warnings(),
      ElementsAre(AllOf(testing::Field(&ParseDiagnostic::severity, DiagnosticSeverity::Warning),
                        ParseErrorIs("Unexpected <style> element contents, expected text or CDATA, "
                                     "found 'ProcessingInstruction'"))));

  const auto styleElement = piResult.result().querySelector("style");
  ASSERT_THAT(styleElement, testing::Optional(testing::_));
  EXPECT_THAT(styleElement->entityHandle().get<components::StylesheetComponent>().text,
              testing::Eq("rect{fill:red}"));
}

TEST(SVGParser, TextContentElementsCollectTextAndChunkBoundaries) {
  const std::string_view textXml(
      R"(<svg xmlns="http://www.w3.org/2000/svg">
           <text>one<tspan>two<g/></tspan><a>three<g/></a>
             <textPath href="#path">four<g/></textPath>
           </text>
         </svg>)");

  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseSVG(textXml, warnings), NoParseError());
}

TEST(SVGParser, UnsupportedNamespacesWarnAndContinueInsideSvg) {
  const std::string_view source(
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:other="http://example.test/other">
           <rect other:attr="value"/>
           <other:rect/>
         </svg>)");

  ParseWarningSink warnings;
  auto documentResult = SVGParser::ParseSVG(source, warnings);

  EXPECT_THAT(documentResult, NoParseError());
  EXPECT_THAT(warnings.warnings(),
              ElementsAre(AllOf(
                  testing::Field(&ParseDiagnostic::severity, DiagnosticSeverity::Warning),
                  ParseErrorIs("Retaining element <other:rect> with an unsupported namespace as "
                               "unknown. Expected '', found 'other'"))));
}

TEST(SVGParser, DeclaredForeignNamespaceAttributesAreRetainedWithoutDiagnostics) {
  const std::string_view source(
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:app="https://example.invalid/ns/app/0">
           <rect app:origin="1 2" width="4" height="4"/>
         </svg>)");

  ParseWarningSink warnings;
  auto documentResult = SVGParser::ParseSVG(source, warnings);
  ASSERT_THAT(documentResult, NoParseError());

  EXPECT_THAT(warnings.warnings(), ElementsAre());
  const SVGElement rect = documentResult.result().querySelector("rect").value();
  EXPECT_THAT(rect.getAttribute(xml::XMLQualifiedNameRef("app", "origin")),
              testing::Optional(RcString("1 2")));
}

TEST(SVGParser, DeclaredForeignNamespaceAttributesSurviveDisabledUserAttributes) {
  const std::string_view source(
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:app="https://example.invalid/ns/app/0">
           <rect app:origin="1 2" width="4" height="4"/>
         </svg>)");
  SVGParser::Options options;
  options.disableUserAttributes = true;

  ParseWarningSink warnings;
  auto documentResult = SVGParser::ParseSVG(source, warnings, options);
  ASSERT_THAT(documentResult, NoParseError());

  EXPECT_THAT(warnings.warnings(), ElementsAre());
  const SVGElement rect = documentResult.result().querySelector("rect").value();
  EXPECT_THAT(rect.getAttribute(xml::XMLQualifiedNameRef("app", "origin")),
              testing::Optional(RcString("1 2")));
}

TEST(SVGParser, XmlPrefixedAttributesAreRetainedWithoutDiagnostics) {
  const std::string_view source(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><text xml:space="preserve">a  b</text></svg>)");

  ParseWarningSink warnings;
  auto documentResult = SVGParser::ParseSVG(source, warnings);
  ASSERT_THAT(documentResult, NoParseError());

  EXPECT_THAT(warnings.warnings(), ElementsAre());
  const SVGElement text = documentResult.result().querySelector("text").value();
  EXPECT_THAT(text.getAttribute(xml::XMLQualifiedNameRef("xml", "space")),
              testing::Optional(RcString("preserve")));
}

TEST(SVGParser, Attributes) {
  const std::string_view attributeXml =
      std::string_view(R"(<svg id="svg1" xmlns="http://www.w3.org/2000/svg">
           <rect stroke="red" user-attribute="value" />
         </svg>)");

  SVGParser::Options options;
  {
    options.disableUserAttributes = false;

    ParseWarningSink warnings;
    auto documentResult = SVGParser::ParseSVG(attributeXml, warnings, options);
    ASSERT_THAT(documentResult, NoParseError());

    EXPECT_THAT(warnings.warnings(), ElementsAre());

    auto maybeRect = documentResult.result().querySelector("rect");
    ASSERT_THAT(maybeRect, testing::Ne(std::nullopt));

    const SVGElement rect = maybeRect.value();

    EXPECT_THAT(rect.getAttribute("stroke"), testing::Optional(RcString("red")));
    EXPECT_THAT(rect.getAttribute("user-attribute"), testing::Optional(RcString("value")));
  }

  {
    options.disableUserAttributes = true;

    ParseWarningSink warnings;
    auto documentResult = SVGParser::ParseSVG(attributeXml, warnings, options);
    ASSERT_THAT(documentResult, NoParseError());

    EXPECT_THAT(warnings.warnings(),
                ElementsAre(ParseWarningIs(
                    2, 30, "Unknown attribute 'user-attribute' (disableUserAttributes: true)")));

    const SVGElement rect = documentResult.result().querySelector("rect").value();

    EXPECT_THAT(rect.getAttribute("stroke"), testing::Optional(RcString("red")));
    EXPECT_THAT(rect.getAttribute("user-attribute"), testing::Eq(std::nullopt));
  }
}

TEST(SVGParser, XmlParseErrors) {
  {
    const std::string_view badXml = std::string_view(R"(<!)");

    ParseWarningSink warnings;
    EXPECT_THAT(SVGParser::ParseSVG(badXml, warnings),
                AllOf(ParseErrorPos(1, 1), ParseErrorIs("Unrecognized node starting with '<!'")));
  }

  {
    const std::string_view badXml(
        R"(<svg id="svg1" viewBox="0 0 200 200" xmlns="http://www.w3.org/2000/svg">
             <path></invalid>
           </svg>)");

    ParseWarningSink warnings;
    EXPECT_THAT(SVGParser::ParseSVG(badXml, warnings),
                AllOf(ParseErrorPos(2, 21), ParseErrorIs("Mismatched closing tag")));
  }
}

TEST(SVGParser, ParseXMLDocumentReportsMissingSvgRoot) {
  xml::XMLParser::Options options = xml::XMLParser::Options::ParseAll();
  auto xmlResult = xml::XMLParser::Parse("<!-- only comments -->", options);
  ASSERT_THAT(xmlResult, NoParseError());

  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseXMLDocument(std::move(xmlResult.result()), warnings),
              ParseErrorIs("No SVG element found in document"));
}

TEST(SVGParser, Warning) {
  const std::string_view simpleXml(
      R"(<svg id="svg1" viewBox="0 0 200 200" xmlns="http://www.w3.org/2000/svg">
           <path d="M 100 100 h 2!" />
         </svg>)");

  // TODO: Add another test to verify warnings from SVGParser and not during render-tree
  // instantiation.
  ParseWarningSink disabled = ParseWarningSink::Disabled();
  auto documentResult = SVGParser::ParseSVG(simpleXml, disabled);
  ASSERT_THAT(documentResult, NoParseError());
  ParseWarningSink warnings;
  RendererUtils::prepareDocumentForRendering(documentResult.result(), /*verbose*/ false, warnings);
  // TODO: Map this offset back to absolute values (2, 24)
  EXPECT_THAT(warnings.warnings(),
              ElementsAre(ParseWarningIs(0, 13, "Failed to parse number: Unexpected character")));
}

TEST(SVGParser, InvalidPresentationAttributeWarnsOnceAndKeepsRawAttribute) {
  const std::string_view invalidXml(
      R"(<svg xmlns="http://www.w3.org/2000/svg">
           <rect stroke-width="notanumber" />
         </svg>)");

  ParseWarningSink warnings;
  auto documentResult = SVGParser::ParseSVG(invalidXml, warnings);
  ASSERT_THAT(documentResult, NoParseError());

  // Exactly one diagnostic: the presentation-attribute value is parsed once, so a failure is
  // reported once. The position is the subparser's own, since an attribute value is not a view
  // into the document text and cannot be mapped back to it.
  EXPECT_THAT(warnings.warnings(),
              ElementsAre(ParseWarningIs(1, 0, "Invalid length or percentage")));

  // A value that fails to parse is still round-tripped as a raw XML attribute.
  const SVGElement rect = documentResult.result().querySelector("rect").value();
  EXPECT_THAT(rect.getAttribute("stroke-width"), testing::Optional(RcString("notanumber")));
}

TEST(SVGParser, InvalidXmlns) {
  const std::string_view invalidXml(R"(<svg id="svg1" viewBox="0 0 200 200" xmlns="invalid">
         </svg>)");

  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseSVG(invalidXml, warnings),
              ParseErrorIs("<svg> has an unexpected namespace URI 'invalid'. "
                           "Expected 'http://www.w3.org/2000/svg'"));

  EXPECT_THAT(warnings.warnings(), ElementsAre(AllOf(ParseErrorIs("Unexpected namespace 'invalid'"),
                                                     ParseErrorPos(1, 37))));
}

TEST(SVGParser, DoubleXmlNs) {
  const std::string_view invalidXml(
      R"(<svg id="svg1" xmlns="http://www.w3.org/2000/svg" xmlns:svg="http://www.w3.org/2000/svg">
            <rect id="rect" />
            <svg:rect svg:id="nsRect" />
         </svg>)");

  ParseWarningSink warnings;
  auto docResult = SVGParser::ParseSVG(invalidXml, warnings);
  ASSERT_THAT(docResult, NoParseError());
  EXPECT_THAT(warnings.warnings(), ElementsAre());

  // Get both <rect> elements and verify they are the right type.
  SVGDocument document = docResult.result();

  auto maybeFirstRect = document.svgElement().firstChild();
  ASSERT_THAT(maybeFirstRect, testing::Ne(std::nullopt));

  const SVGElement firstRect = maybeFirstRect.value();
  EXPECT_THAT(firstRect.tagName(), testing::Eq("rect"));
  EXPECT_EQ(firstRect.type(), ElementType::Rect);

  // Verify the attribute is set correctly.
  EXPECT_THAT(firstRect.getAttribute("id"), testing::Optional(RcString("rect")));

  auto maybeSecondRect = maybeFirstRect->nextSibling();
  ASSERT_THAT(maybeSecondRect, testing::Ne(std::nullopt));

  const SVGElement secondRect = maybeSecondRect.value();
  EXPECT_THAT(secondRect.tagName(), testing::Eq(xml::XMLQualifiedNameRef("svg", "rect")));
  EXPECT_EQ(secondRect.type(), ElementType::Rect);

  // Verify the attribute is set correctly.
  EXPECT_THAT(secondRect.getAttribute(xml::XMLQualifiedNameRef("svg", "id")),
              testing::Optional(RcString("nsRect")));
}

TEST(SVGParser, PrefixedXmlns) {
  const std::string_view xmlnsXml(
      R"(<svg:svg viewBox="0 0 200 200" xmlns:svg="http://www.w3.org/2000/svg">
           <svg:path d="M 100 100 h 2" />
         </svg:svg>)");

  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseSVG(xmlnsXml, warnings), NoParseError());

  EXPECT_THAT(warnings.warnings(), ElementsAre());
}

TEST(SVGParser, PrefixedXmlnsWithAttributes) {
  const std::string_view xmlnsXml(
      R"(<svg:svg viewBox="0 0 200 200" xmlns:svg="http://www.w3.org/2000/svg">
           <svg:path svg:d="M 100 100 h 2" />
         </svg:svg>)");

  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseSVG(xmlnsXml, warnings), NoParseError());

  EXPECT_THAT(warnings.warnings(), ElementsAre());
}

TEST(SVGParser, MismatchedNamespace) {
  {
    const std::string_view mismatchedSvgXmlnsXml(
        R"(<svg viewBox="0 0 200 200" xmlns:svg="http://www.w3.org/2000/svg">
             <svg:path d="M 100 100 h 2" />
           </svg>)");

    ParseWarningSink warnings;
    EXPECT_THAT(
        SVGParser::ParseSVG(mismatchedSvgXmlnsXml, warnings),
        AllOf(ParseErrorPos(1, 0), ParseErrorIs("<svg> has an empty namespace "
                                                "URI. Expected 'http://www.w3.org/2000/svg'")));
  }

  {
    const std::string_view mismatchedXmlnsXml(
        R"(<svg:svg viewBox="0 0 200 200" xmlns:svg="http://www.w3.org/2000/svg">
             <path d="M 100 100 h 2" />
           </svg:svg>)");

    ParseWarningSink warnings;
    EXPECT_THAT(SVGParser::ParseSVG(mismatchedXmlnsXml, warnings), NoParseError());

    EXPECT_THAT(
        warnings.warnings(),
        ElementsAre(AllOf(
            ParseErrorPos(2, 13),
            ParseErrorRange(mismatchedXmlnsXml.find("<path"), mismatchedXmlnsXml.find("<path")),
            testing::Field(&ParseDiagnostic::severity, DiagnosticSeverity::Warning),
            ParseErrorIs("Retaining element <path> with an unsupported namespace as "
                         "unknown. Expected 'svg', found ''"))));
  }

  {
    const std::string_view invalidAttributeNsXml(
        R"(<svg:svg viewBox="0 0 200 200" xmlns:svg="http://www.w3.org/2000/svg">
             <svg:path invalid:d="M 100 100 h 2" />
           </svg:svg>)");

    ParseWarningSink warnings;
    auto documentResult = SVGParser::ParseSVG(invalidAttributeNsXml, warnings);
    ASSERT_THAT(documentResult, NoParseError());

    EXPECT_THAT(warnings.warnings(),
                ElementsAre(AllOf(
                    ParseErrorPos(2, 23),
                    testing::Field(&ParseDiagnostic::severity, DiagnosticSeverity::Warning),
                    ParseErrorIs("Retaining attribute 'invalid:d' with undeclared namespace prefix "
                                 "'invalid' without SVG interpretation"))));
    const std::optional<SVGElement> path = documentResult.result().svgElement().firstChild();
    ASSERT_THAT(path, testing::Ne(std::nullopt));
    EXPECT_THAT(path->getAttribute(xml::XMLQualifiedNameRef("invalid", "d")),
                testing::Optional(RcString("M 100 100 h 2")));
  }
}

TEST(SVGParser, RootElementNotSvgFails) {
  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseSVG(R"(<foo xmlns="http://www.w3.org/2000/svg"/>)", warnings),
              ParseErrorIs("Unexpected element <foo> at root, first element must be <svg>"));
}

TEST(SVGParser, UnsupportedDeclaredEncodingFollowsRawByteValidation) {
  ParseWarningSink warnings;
  constexpr std::string_view prefix =
      "<?xml version='1.0' encoding='Windows-1251'?>"
      "<svg xmlns='http://www.w3.org/2000/svg'><text>";
  EXPECT_THAT(SVGParser::ParseSVG(std::string(prefix) + "ASCII</text></svg>", warnings),
              ParseErrorIs(testing::HasSubstr("Unsupported XML encoding")));
  EXPECT_THAT(SVGParser::ParseSVG(std::string(prefix) + "\xCF\xF0</text></svg>", warnings),
              ParseErrorIs("Invalid UTF-8 sequence"));
}

namespace {

std::string EncodeSvgAsciiAsUtf16(std::string_view ascii, bool littleEndian, bool withBom) {
  std::string bytes;
  bytes.reserve((ascii.size() + (withBom ? 1u : 0u)) * 2u);
  const auto appendUnit = [&](uint16_t unit) {
    if (littleEndian) {
      bytes.push_back(static_cast<char>(unit & 0xFFu));
      bytes.push_back(static_cast<char>((unit >> 8) & 0xFFu));
    } else {
      bytes.push_back(static_cast<char>((unit >> 8) & 0xFFu));
      bytes.push_back(static_cast<char>(unit & 0xFFu));
    }
  };
  if (withBom) {
    appendUnit(0xFEFFu);
  }
  for (unsigned char ch : ascii) {
    appendUnit(static_cast<uint16_t>(ch));
  }
  return bytes;
}

}  // namespace

TEST(SVGParser, ParsesUtf16LeAndBeSvgWithBom) {
  for (const bool littleEndian : {true, false}) {
    SCOPED_TRACE(littleEndian ? "LE" : "BE");
    const std::string svg = EncodeSvgAsciiAsUtf16(
        "<?xml version='1.0' encoding='UTF-16'?>"
        "<svg xmlns='http://www.w3.org/2000/svg'><rect id='r' width='10' height='20'/></svg>",
        littleEndian, /*withBom=*/true);

    ParseWarningSink warnings;
    auto result = SVGParser::ParseSVG(svg, warnings);
    ASSERT_THAT(result, NoParseError());
    EXPECT_EQ(result.result().svgElement().type(), ElementType::SVG);
    auto rect = result.result().querySelector("#r");
    ASSERT_TRUE(rect.has_value());
    EXPECT_EQ(rect->type(), ElementType::Rect);
  }
}

/// A warning names the line and column in the text, not in the bytes of the UTF-16 file.
TEST(SVGParser, WarningOfUtf16FileNamesTheLineOfTheText) {
  const std::string svg =
      "<?xml version='1.0' encoding='UTF-16'?>\n<svg xmlns='http://www.w3.org/2000/svg'>" +
      std::string(20, '\n') + "<style>\n  @import 'a.css' supports(!);</style>\n</svg>";
  for (const bool littleEndian : {true, false}) {
    for (const bool withBom : {true, false}) {
      SCOPED_TRACE(testing::Message() << "littleEndian=" << littleEndian << " bom=" << withBom);
      ParseWarningSink warnings;
      ASSERT_THAT(SVGParser::ParseSVG(EncodeSvgAsciiAsUtf16(svg, littleEndian, withBom), warnings),
                  NoParseError());
      EXPECT_THAT(warnings.warnings(),
                  ElementsAre(ParseWarningIs(23, 2, testing::Eq(kIgnoredImport))));
    }
  }
}

TEST(SVGParser, RejectsMalformedAndMismatchedUtf16Svg) {
  ParseWarningSink warnings;

  // Mismatched encoding declaration (UTF-16LE bytes declaring UTF-8).
  const std::string mismatched = EncodeSvgAsciiAsUtf16(
      "<?xml version='1.0' encoding='UTF-8'?><svg xmlns='http://www.w3.org/2000/svg'/>",
      /*littleEndian=*/true, /*withBom=*/true);
  EXPECT_THAT(SVGParser::ParseSVG(mismatched, warnings),
              ParseErrorIs(testing::HasSubstr("Unsupported XML encoding")));

  // Unpaired high surrogate in UTF-16BE SVG.
  std::string unpaired = EncodeSvgAsciiAsUtf16("<svg xmlns='http://www.w3.org/2000/svg'><title>",
                                               /*littleEndian=*/false, /*withBom=*/true);
  unpaired.push_back(static_cast<char>(0xD8));
  unpaired.push_back(static_cast<char>(0x00));
  unpaired += EncodeSvgAsciiAsUtf16("</title></svg>", /*littleEndian=*/false, /*withBom=*/false);
  EXPECT_THAT(SVGParser::ParseSVG(unpaired, warnings),
              ParseErrorIs(testing::HasSubstr("unpaired high surrogate")));

  // Odd byte count in UTF-16LE SVG.
  std::string truncated = EncodeSvgAsciiAsUtf16("<svg xmlns='http://www.w3.org/2000/svg'/>",
                                                /*littleEndian=*/true, /*withBom=*/true);
  truncated.pop_back();
  EXPECT_THAT(SVGParser::ParseSVG(truncated, warnings),
              ParseErrorIs(testing::HasSubstr("odd byte count")));
}

TEST(SVGParser, UnknownElementInSvgNamespace) {
  ParseWarningSink warnings;
  auto result = SVGParser::ParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><notAnElement id="u"/></svg>)", warnings);
  ASSERT_THAT(result, NoParseError());

  auto unknown = result.result().querySelector("#u");
  ASSERT_TRUE(unknown.has_value());
  EXPECT_EQ(unknown->type(), ElementType::Unknown);
  EXPECT_THAT(unknown->tagName(), testing::Eq("notAnElement"));
}

TEST(SVGParser, ForeignNamespaceElementsAreRetainedAsUnknown) {
  ParseWarningSink warnings;
  auto result = source::SourceView::Open(
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:other="http://example.test/other">)"
      R"(<other:group id="foreign" custom="kept"><rect id="inner" width="10" height="10"/>))"
      R"(</other:group></svg>)",
      warnings);
  ASSERT_THAT(result, NoParseError());
  source::SourceView view = std::move(result).result();
  SVGDocument& document = view.document();

  // Retained and selectable, like unknown SVG-namespace elements.
  auto foreign = document.querySelector("#foreign");
  ASSERT_TRUE(foreign.has_value());
  EXPECT_EQ(foreign->type(), ElementType::Unknown);

  // SVG-namespace children inside the foreign wrapper project normally.
  auto inner = document.querySelector("#inner");
  ASSERT_TRUE(inner.has_value());
  EXPECT_EQ(inner->type(), ElementType::Rect);
  EXPECT_THAT(inner->getAttribute("width"), testing::Optional(RcString("10")));

  // The shared XML tree keeps the foreign element with attributes and source locations.
  xml::XMLDocument xmlDoc = document.xmlDocument();
  std::optional<xml::XMLNode> svgNode = xmlDoc.root().firstChild();
  ASSERT_TRUE(svgNode.has_value());
  std::optional<xml::XMLNode> foreignNode = svgNode->firstChild();
  ASSERT_TRUE(foreignNode.has_value());
  EXPECT_EQ(foreignNode->tagName(), xml::XMLQualifiedName(RcString("other"), RcString("group")));
  EXPECT_THAT(foreignNode->getAttribute("custom"), testing::Optional(RcString("kept")));
  std::optional<SourceRange> location = foreignNode->getNodeLocation();
  ASSERT_TRUE(location.has_value());
  ASSERT_TRUE(location->start.offset.has_value());
  ASSERT_TRUE(location->end.offset.has_value());
  const std::string_view source = view.sourceText();
  EXPECT_THAT(
      source.substr(*location->start.offset, *location->end.offset - *location->start.offset),
      testing::StartsWith("<other:group"));
}

TEST(SVGParser, BrowserActiveMarkupIsInertInProjectionButRetainedInSource) {
  constexpr std::string_view source =
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="8" height="8">
  <frame id="html-frame" xmlns="http://www.w3.org/1999/xhtml" src="javascript:marker()"/>
  <iframe id="html-iframe" xmlns="http://www.w3.org/1999/xhtml" srcdoc="marker"/>
  <foreignObject id="foreign"><script id="script">marker()</script></foreignObject>
  <svg id="nested" onload="marker()"/>
  <a id="link" href="#safe"><animate id="animated-href" attributeName="href"
      values="JavaScript:marker()"/></a>
</svg>)svg";
  ParseWarningSink warnings;
  auto result = source::SourceView::Open(source, warnings);
  ASSERT_THAT(result, NoParseError());
  source::SourceView view = std::move(result).result();
  SVGDocument& document = view.document();

  for (const char* id : {"html-frame", "html-iframe"}) {
    SCOPED_TRACE(id);
    auto element = document.querySelector(std::string("#") + id);
    ASSERT_THAT(element, testing::Ne(std::nullopt));
    EXPECT_THAT(element->type(), testing::Eq(ElementType::Unknown));
  }
  const auto script = document.querySelector("#script");
  ASSERT_THAT(script, testing::Ne(std::nullopt));
  EXPECT_THAT(script->type(), testing::Eq(ElementType::Script));
  const auto foreign = document.querySelector("#foreign");
  ASSERT_THAT(foreign, testing::Ne(std::nullopt));
  EXPECT_THAT(foreign->type(), testing::Eq(ElementType::ForeignObject));
  const auto nested = document.querySelector("#nested");
  ASSERT_THAT(nested, testing::Ne(std::nullopt));
  EXPECT_THAT(nested->type(), testing::Eq(ElementType::SVG));
  const auto animatedHref = document.querySelector("#animated-href");
  ASSERT_THAT(animatedHref, testing::Ne(std::nullopt));
  EXPECT_THAT(animatedHref->type(), testing::Eq(ElementType::Animate));
  EXPECT_THAT(view.sourceText(), testing::Eq(source));
  EXPECT_THAT(view.sourceText(), testing::HasSubstr("onload="));
}

TEST(SVGParser, XmlStylesheetInstructionIsParsedAsProcessingInstruction) {
  ParseWarningSink warnings;
  auto result = SVGParser::ParseSVG(
      "<?xml version='1.0' encoding='UTF-8'?>"
      "<?xml-stylesheet type='text/xsl' href='data:text/xsl,marker'?>"
      "<svg xmlns='http://www.w3.org/2000/svg'/>",
      warnings);
  ASSERT_THAT(result, NoParseError());
  EXPECT_EQ(result.result().svgElement().type(), ElementType::SVG);
  EXPECT_TRUE(warnings.warnings().empty());
}

TEST(SVGParser, MisplacedXmlDeclarationIsRejectedBeforeSvgProjection) {
  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseSVG("<?xml-stylesheet type='text/css' href='style.css'?>"
                                  "<?xml version='1.0' encoding='UTF-8'?>"
                                  "<svg xmlns='http://www.w3.org/2000/svg'/>",
                                  warnings),
              ParseErrorIs("XML declaration is only allowed at the start of the document"));
  EXPECT_THAT(SVGParser::ParseSVG("<svg xmlns='http://www.w3.org/2000/svg'>"
                                  "<?xml version='1.0'?>"
                                  "</svg>",
                                  warnings),
              ParseErrorIs("XML declaration is only allowed at the start of the document"));
}

TEST(SVGParser, ForeignNamespaceSubtreeWarnsOnceAndCountsTowardCaps) {
  // A retained foreign subtree materializes one entity per element and is charged to the
  // tree-node and depth caps like any other content. Under the default caps a large subtree
  // parses, and the unsupported-namespace warning is reported once at the top of the subtree
  // rather than once per descendant.
  constexpr int kForeignDescendants = 512;
  std::string source =
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:other="http://example.test/other">)"
      R"(<other:root id="foreign-root">)";
  for (int i = 0; i < kForeignDescendants; ++i) {
    source += "<other:child/>";
  }
  source += "</other:root></svg>";

  ParseWarningSink warnings;
  auto result = SVGParser::ParseSVG(source, warnings);
  ASSERT_THAT(result, NoParseError());

  std::vector<std::string> retentionWarnings;
  std::string allWarnings;
  for (const ParseDiagnostic& warning : warnings.warnings()) {
    allWarnings += warning.reason.str();
    allWarnings += "\n";
    if (warning.reason.str().find("Retaining element") != std::string::npos) {
      retentionWarnings.push_back(warning.reason.str());
    }
  }
  ASSERT_EQ(retentionWarnings.size(), 1u) << allWarnings;
  EXPECT_THAT(retentionWarnings[0], testing::HasSubstr("other:root"));

  auto foreignRoot = result.result().querySelector("#foreign-root");
  ASSERT_TRUE(foreignRoot.has_value());
  EXPECT_EQ(foreignRoot->type(), ElementType::Unknown);
}

TEST(SVGParser, ForeignNamespaceNestingDoesNotSuppressALaterForeignSibling) {
  // The suppression state is counted, not a flag: leaving a foreign element nested inside a
  // foreign element must restore "inside a foreign subtree", while leaving the outer one must
  // clear it so the next top-level foreign element is still reported.
  ParseWarningSink warnings;
  auto result = SVGParser::ParseSVG(
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:other="http://example.test/other">)"
      R"(<other:outer><other:inner/></other:outer>)"
      R"(<other:sibling/>)"
      R"(</svg>)",
      warnings);
  ASSERT_THAT(result, NoParseError());

  std::vector<std::string> retentionWarnings;
  std::string allWarnings;
  for (const ParseDiagnostic& warning : warnings.warnings()) {
    allWarnings += warning.reason.str();
    allWarnings += "\n";
    if (warning.reason.str().find("Retaining element") != std::string::npos) {
      retentionWarnings.push_back(warning.reason.str());
    }
  }
  ASSERT_EQ(retentionWarnings.size(), 2u) << allWarnings;
  EXPECT_THAT(retentionWarnings[0], testing::HasSubstr("other:outer"));
  EXPECT_THAT(retentionWarnings[1], testing::HasSubstr("other:sibling"));
}

TEST(SVGParser, ForeignNamespaceSubtreeExceedingTreeNodeCapIsRejected) {
  // The cap is enforced on the retained subtree, so a foreign document cannot buy unbounded
  // entities by being foreign.
  SVGParser::Options options;
  options.maximumTreeNodes = 8;

  std::string source =
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:other="http://example.test/other">)"
      R"(<other:root>)";
  for (int i = 0; i < 32; ++i) {
    source += "<other:child/>";
  }
  source += "</other:root></svg>";

  ParseWarningSink warnings;
  auto result = SVGParser::ParseSVG(source, warnings, options);
  EXPECT_THAT(result, ParseErrorIs(testing::HasSubstr("count exceeded")));
}

TEST(SVGParser, AnimationElementsDoNotRequireExperimentalOptIn) {
  const std::string_view source(
      R"(<svg xmlns="http://www.w3.org/2000/svg"><animate id="a" attributeName="x"/></svg>)");

  {
    // Animation elements are enabled by the default parser.
    ParseWarningSink warnings;
    auto result = SVGParser::ParseSVG(source, warnings);
    ASSERT_THAT(result, NoParseError());

    auto element = result.result().querySelector("#a");
    ASSERT_TRUE(element.has_value());
    EXPECT_EQ(element->type(), ElementType::Animate);
  }

  {
    SVGParser::Options options;
    options.enableExperimental = true;

    ParseWarningSink warnings;
    auto result = SVGParser::ParseSVG(source, warnings, options);
    ASSERT_THAT(result, NoParseError());

    auto element = result.result().querySelector("#a");
    ASSERT_TRUE(element.has_value());
    EXPECT_EQ(element->type(), ElementType::Animate);
  }
}

TEST(SVGParser, NestedStyleElementContentsWarningPropagates) {
  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseSVG(
                  R"(<svg xmlns="http://www.w3.org/2000/svg"><g><style><rect/></style></g></svg>)",
                  warnings),
              NoParseError());
  EXPECT_THAT(
      warnings.warnings(),
      ElementsAre(AllOf(testing::Field(&ParseDiagnostic::severity, DiagnosticSeverity::Warning),
                        ParseErrorIs("Unexpected <style> element contents, expected text or CDATA, "
                                     "found 'Element'"))));
}

TEST(SVGParser, GzipErrors) {
  {
    // Gzip magic bytes with no payload.
    const std::string_view truncated("\x1f\x8b", 2);
    ParseWarningSink warnings;
    EXPECT_THAT(SVGParser::ParseSVG(truncated, warnings),
                ParseErrorIs(testing::HasSubstr("Failed to decompress gzip data")));
  }

  {
    // Valid magic bytes followed by a corrupt stream.
    std::string corrupt("\x1f\x8b", 2);
    corrupt += std::string(32, 'x');

    ParseWarningSink warnings;
    EXPECT_THAT(SVGParser::ParseSVG(corrupt, warnings), ParseErrorIs(testing::HasSubstr("gzip")));
  }
}

TEST(SVGParser, InlineSvgWithExplicitInvalidNamespaceFails) {
  SVGParser::Options options;
  options.parseAsInlineSVG = true;

  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseSVG(R"(<svg xmlns="invalid"></svg>)", warnings, options),
              ParseErrorIs("<svg> has an unexpected namespace URI 'invalid'. "
                           "Expected 'http://www.w3.org/2000/svg'"));
}

TEST(SVGParser, PrefixedXmlnsDeclaredBeforeDefault) {
  const std::string_view source(
      R"(<svg xmlns:s="http://www.w3.org/2000/svg" xmlns="http://www.w3.org/2000/svg">
           <rect id="plain"/>
           <s:rect s:id="prefixed"/>
         </svg>)");

  ParseWarningSink warnings;
  auto result = SVGParser::ParseSVG(source, warnings);
  ASSERT_THAT(result, NoParseError());
  EXPECT_THAT(warnings.warnings(), ElementsAre());

  SVGDocument document = result.result();
  auto plain = document.querySelector("#plain");
  ASSERT_TRUE(plain.has_value());
  EXPECT_EQ(plain->type(), ElementType::Rect);

  auto prefixed = document.svgElement().lastChild();
  ASSERT_TRUE(prefixed.has_value());
  EXPECT_EQ(prefixed->type(), ElementType::Rect);
  EXPECT_THAT(prefixed->tagName(), testing::Eq(xml::XMLQualifiedNameRef("s", "rect")));
}

TEST(SVGParser, ParseXMLDocumentSuccessAndRootError) {
  xml::XMLParser::Options xmlOptions = xml::XMLParser::Options::ParseAll();

  {
    auto xmlResult = xml::XMLParser::Parse(
        R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r"/></svg>)", xmlOptions);
    ASSERT_THAT(xmlResult, NoParseError());

    ParseWarningSink warnings;
    auto result = SVGParser::ParseXMLDocument(std::move(xmlResult.result()), warnings);
    ASSERT_THAT(result, NoParseError());
    EXPECT_TRUE(result.result().querySelector("#r").has_value());
  }

  {
    auto xmlResult = xml::XMLParser::Parse("<foo/>", xmlOptions);
    ASSERT_THAT(xmlResult, NoParseError());

    ParseWarningSink warnings;
    EXPECT_THAT(SVGParser::ParseXMLDocument(std::move(xmlResult.result()), warnings),
                ParseErrorIs("Unexpected element <foo> at root, first element must be <svg>"));
  }
}

TEST(SVGParser, ParseXMLDocumentEnforcesConversionTreeNodeLimit) {
  xml::XMLDocument xmlDocument;
  xml::XMLNode svg = xml::XMLNode::CreateElementNode(xmlDocument, "svg");
  svg.setAttribute("xmlns", "http://www.w3.org/2000/svg");
  xmlDocument.root().appendChild(svg);
  svg.appendChild(xml::XMLNode::CreateElementNode(xmlDocument, "rect"));
  svg.appendChild(xml::XMLNode::CreateElementNode(xmlDocument, "circle"));

  SVGParser::Options options;
  options.maximumTreeNodes = 2;
  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseXMLDocument(std::move(xmlDocument), warnings, options),
              ParseErrorIs(testing::HasSubstr("tree-node count")));
}

TEST(SVGParser, ParseXMLDocumentEnforcesConversionTreeDepthLimit) {
  xml::XMLDocument xmlDocument;
  xml::XMLNode svg = xml::XMLNode::CreateElementNode(xmlDocument, "svg");
  svg.setAttribute("xmlns", "http://www.w3.org/2000/svg");
  xmlDocument.root().appendChild(svg);
  xml::XMLNode group = xml::XMLNode::CreateElementNode(xmlDocument, "g");
  svg.appendChild(group);
  group.appendChild(xml::XMLNode::CreateElementNode(xmlDocument, "rect"));

  SVGParser::Options options;
  options.maximumTreeDepth = 2;
  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseXMLDocument(std::move(xmlDocument), warnings, options),
              ParseErrorIs(testing::HasSubstr("element depth")));
}

/// How much stack it takes to convert an XML document with \p levels nested groups.
std::size_t StackBytesUsedToConvertNestedGroups(int levels) {
  std::string source = R"(<svg xmlns="http://www.w3.org/2000/svg">)";
  for (int i = 0; i < levels; ++i) {
    source += "<g>";
  }
  for (int i = 0; i < levels; ++i) {
    source += "</g>";
  }
  source += "</svg>";

  return StackBytesUsedBy([&source, levels](MeasuredStack& stack) {
    ParseWarningSink warnings = ParseWarningSink::Disabled();
    xml::XMLParser::Options xmlOptions;
    xmlOptions.maxNestingDepth = levels + 1;
    auto xmlDocument = xml::XMLParser::Parse(source, warnings, xmlOptions);
    ASSERT_THAT(xmlDocument, NoParseError());

    SVGParser::Options options;
    options.maximumTreeDepth = static_cast<std::size_t>(levels) + 1;
    stack.restart();
    EXPECT_THAT(SVGParser::ParseXMLDocument(std::move(xmlDocument.result()), warnings, options),
                NoParseError());
  });
}

// A caller can raise the limit for the tree depth, so the stack that the conversion needs must not
// grow with it.
TEST(SVGParser, StackUseDoesNotGrowWithTreeDepth) {
  const std::size_t shallow = StackBytesUsedToConvertNestedGroups(10);
  const std::size_t deep = StackBytesUsedToConvertNestedGroups(1000);

  // Memory allocation can need a different amount of stack in each run.
  EXPECT_THAT(deep, testing::Le(shallow + 16 * 1024));
}

TEST(SVGParser, ParseSVGAppliesConversionLimitsToRawInput) {
  SVGParser::Options options;
  options.maximumTreeNodes = 2;
  ParseWarningSink warnings;
  EXPECT_THAT(
      SVGParser::ParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect/><circle/></svg>)",
                          warnings, options),
      ParseErrorIs(testing::HasSubstr("element count")));
}

TEST(SVGParser, ParseSVGAppliesConversionDepthLimitToRawInput) {
  SVGParser::Options options;
  options.maximumTreeDepth = 2;
  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseSVG(R"(<svg xmlns="http://www.w3.org/2000/svg"><g><rect/></g></svg>)",
                                  warnings, options),
              ParseErrorIs(testing::AnyOf(testing::HasSubstr("nesting depth"),
                                          testing::HasSubstr("element depth"))));
}

TEST(SVGParser, ProgrammaticDocumentStyleWithoutSourceLocations) {
  // Build an XML document via the DOM API. Its nodes have no source offsets, exercising the
  // <style> source-map fallback paths.
  xml::XMLDocument xmlDocument;

  xml::XMLNode svg = xml::XMLNode::CreateElementNode(xmlDocument, "svg");
  svg.setAttribute("xmlns", "http://www.w3.org/2000/svg");
  xmlDocument.root().appendChild(svg);

  xml::XMLNode style = xml::XMLNode::CreateElementNode(xmlDocument, "style");
  svg.appendChild(style);
  style.appendChild(xml::XMLNode::CreateDataNode(xmlDocument, "rect { fill: red; }"));

  ParseWarningSink warnings;
  auto result = SVGParser::ParseXMLDocument(std::move(xmlDocument), warnings);
  ASSERT_THAT(result, NoParseError());

  auto styleElement = result.result().querySelector("style");
  ASSERT_TRUE(styleElement.has_value());
  const auto& stylesheet = styleElement->entityHandle().get<components::StylesheetComponent>();
  EXPECT_EQ(stylesheet.text, "rect { fill: red; }");
  EXPECT_FALSE(stylesheet.stylesheet.rules().empty());
}

TEST(SVGParser, DescriptiveElementsCaptureTextContent) {
  const std::string_view source(
      R"(<svg xmlns="http://www.w3.org/2000/svg">
           <title id="t">Hello<!-- ignored --><![CDATA[ World]]></title>
         </svg>)");

  ParseWarningSink warnings;
  auto result = SVGParser::ParseSVG(source, warnings);
  ASSERT_THAT(result, NoParseError());

  auto title = result.result().querySelector("#t");
  ASSERT_TRUE(title.has_value());
  const auto& descriptiveText = title->entityHandle().get<components::DescriptiveTextComponent>();
  EXPECT_EQ(descriptiveText.text, "Hello World");
}

TEST(SVGParser, AttributeDiagnosticsPrecedeContentBudgetDiagnostics) {
  ParseWarningSink warnings;
  SVGParser::Options options;
  options.maximumContentProjectionChunks = 1;
  auto result = SVGParser::ParseSVG(
      "<svg xmlns='http://www.w3.org/2000/svg'>"
      "<text stroke-width='invalid'>one<![CDATA[two]]></text></svg>",
      warnings, options);
  ASSERT_THAT(result, NoParseError());
  EXPECT_THAT(warnings.warnings(),
              ElementsAre(testing::Field(&ParseDiagnostic::reason,
                                         testing::Eq("Invalid length or percentage")),
                          testing::Field(&ParseDiagnostic::reason,
                                         testing::HasSubstr("content-projection budget"))));
  const auto text = result.result().querySelector("text");
  ASSERT_THAT(text, testing::Ne(std::nullopt));
  EXPECT_THAT(text->getAttribute("stroke-width"), testing::Optional(RcString("invalid")));
  // Text stays in the XML tree even when the projected TextComponent is rejected.
  EXPECT_THAT(text->cast<SVGTextElement>().textContent(), testing::Eq("onetwo"));
  const auto* projectedText = text->entityHandle().try_get<components::TextComponent>();
  if (projectedText != nullptr) {
    EXPECT_THAT(projectedText->text, testing::IsEmpty());
  }
}

TEST(SVGParser, NestedElementsConsumeTextChunksButNotDescriptiveChunks) {
  for (const std::string_view tag : {"text", "title", "desc", "metadata"}) {
    SCOPED_TRACE(tag);
    const std::string source = "<svg xmlns='http://www.w3.org/2000/svg'><" + std::string(tag) +
                               " id='parent'>one<g/><!-- ignored --><![CDATA[two]]></" +
                               std::string(tag) + "></svg>";
    for (const std::size_t limit : {2u, 3u}) {
      SCOPED_TRACE(limit);
      SVGParser::Options options;
      options.maximumContentProjectionChunks = limit;
      ParseWarningSink warnings;
      auto result = SVGParser::ParseSVG(source, warnings, options);
      ASSERT_THAT(result, NoParseError());
      const auto parent = result.result().querySelector("#parent");
      ASSERT_THAT(parent, testing::Ne(std::nullopt));
      const bool rejected = tag == "text" && limit == 2;
      if (tag == "text") {
        // Text stays in the XML tree even when the projected TextComponent is rejected.
        EXPECT_THAT(parent->cast<SVGTextElement>().textContent(), testing::Eq("onetwo"));
        const auto* projectedText = parent->entityHandle().try_get<components::TextComponent>();
        const std::string_view projected =
            projectedText != nullptr ? std::string_view(projectedText->text) : std::string_view();
        EXPECT_THAT(projected, testing::Eq(rejected ? "" : "onetwo"));
      } else {
        EXPECT_THAT(parent->entityHandle().get<components::DescriptiveTextComponent>().text,
                    testing::Eq("onetwo"));
      }
      EXPECT_THAT(result.result()
                      .registry()
                      .ctx()
                      .get<components::ParsedPayloadResourceBudget>()
                      .securityStats()
                      .rejected,
                  testing::Eq(rejected));
      if (rejected) {
        EXPECT_THAT(warnings.warnings(),
                    ElementsAre(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("content-projection budget"))));
      } else {
        EXPECT_THAT(warnings.warnings(), testing::IsEmpty());
      }
    }
  }
}

namespace {

/// Per-element lookup probes in the parser's per-element tables, after parsing \p elementCount
/// sibling elements.
struct ParseLookupProbes {
  double payloadReservationsPerElement = 0;  //!< ParsedPayloadResourceBudget lookups.
  double namespaceScopesPerElement = 0;      //!< XMLNamespaceContext scope cache lookups.
};

std::ostream& operator<<(std::ostream& os, const ParseLookupProbes& probes) {
  return os << "{payloadReservationsPerElement=" << probes.payloadReservationsPerElement
            << ", namespaceScopesPerElement=" << probes.namespaceScopesPerElement << "}";
}

ParseLookupProbes CountParseLookupProbes(int elementCount) {
  std::string source = R"(<svg xmlns="http://www.w3.org/2000/svg">)";
  for (int i = 0; i < elementCount; ++i) {
    source += R"(<rect width="1" height="1" fill="red"/>)";
  }
  source += "</svg>";

  ParseWarningSink warnings;
  auto result = SVGParser::ParseSVG(source, warnings);
  EXPECT_THAT(result, NoParseError());
  if (result.hasError()) {
    return {};
  }
  const Registry& registry = result.result().registry();
  const double elements = static_cast<double>(elementCount);
  return {
      .payloadReservationsPerElement =
          static_cast<double>(registry.ctx()
                                  .get<components::ParsedPayloadResourceBudget>()
                                  .lookupProbesForTesting()) /
          elements,
      .namespaceScopesPerElement =
          static_cast<double>(registry.ctx()
                                  .get<xml::components::XMLNamespaceContext>()
                                  .scopeCacheProbesForTesting()) /
          elements,
  };
}

}  // namespace

// Each element owns one entry in these tables, so a lookup that scans them makes parsing
// quadratic. Quadrupling the document must not raise the per-element lookup cost.
TEST(SVGParser, PerElementTableLookupsDoNotGrowWithTheDocument) {
  constexpr double kMaximumProbesPerElement = 8;
  for (const int elementCount : {500, 2000}) {
    SCOPED_TRACE(testing::Message() << elementCount << " elements");
    EXPECT_THAT(CountParseLookupProbes(elementCount),
                AllOf(testing::Field("payloadReservationsPerElement",
                                     &ParseLookupProbes::payloadReservationsPerElement,
                                     testing::Le(kMaximumProbesPerElement)),
                      testing::Field("namespaceScopesPerElement",
                                     &ParseLookupProbes::namespaceScopesPerElement,
                                     testing::Le(kMaximumProbesPerElement))));
  }
}

namespace {

/// Per-removed-text-node maintenance work during SVG parsing of `<text>` children containing
/// character data.
struct ProjectedTextRemovalWork {
  double namespaceScopeMaintenancePerNode = 0;  //!< XMLNamespaceContext invalidation/destroy work.
};

ProjectedTextRemovalWork CountProjectedTextRemovalWork(std::string_view childTagName,
                                                       int childCount) {
  std::string source = R"(<svg xmlns="http://www.w3.org/2000/svg"><text>)";
  source.reserve(source.size() +
                 static_cast<std::size_t>(childCount) * (childTagName.size() * 2 + 6) + 16);
  for (int i = 0; i < childCount; ++i) {
    source += '<';
    source += childTagName;
    source += ">a</";
    source += childTagName;
    source += '>';
  }
  source += "</text></svg>";

  ParseWarningSink warnings;
  auto result = SVGParser::ParseSVG(source, warnings);
  EXPECT_THAT(result, NoParseError());
  if (result.hasError()) {
    return {};
  }

  const Registry& registry = result.result().registry();
  const double removedNodes = static_cast<double>(childCount);
  return {
      .namespaceScopeMaintenancePerNode =
          static_cast<double>(registry.ctx()
                                  .get<xml::components::XMLNamespaceContext>()
                                  .scopeMaintenanceWorkForTesting()) /
          removedNodes,
  };
}

}  // namespace

// Removing each projected character-data child inside `<text>` must not scan the namespace-scope
// cache.
TEST(SVGParser, ProjectedTextRemovalWorkDoesNotGrowWithTheDocument) {
  constexpr double kMaximumWorkPerRemovedTextNode = 8;
  for (const std::string_view childTagName : {std::string_view("tspan"), std::string_view("g")}) {
    for (const int childCount : {500, 2000}) {
      SCOPED_TRACE(testing::Message() << childCount << " <" << childTagName << "> children");
      const ProjectedTextRemovalWork work = CountProjectedTextRemovalWork(childTagName, childCount);
      const std::string prefix = std::string(childTagName) + "_" + std::to_string(childCount) + "_";
      RecordProperty(prefix + "namespaceScopeMaintenancePerNode",
                     std::to_string(work.namespaceScopeMaintenancePerNode));
      EXPECT_THAT(work.namespaceScopeMaintenancePerNode,
                  testing::Le(kMaximumWorkPerRemovedTextNode));
    }
  }
}

TEST(SVGParser, TextContentSkipsCommentsAndCollectsCData) {
  const std::string_view source(
      R"(<svg xmlns="http://www.w3.org/2000/svg">
           <text id="text">one<!-- c --><![CDATA[two]]><tspan id="span"><![CDATA[three]]><!-- c --></tspan><a id="link"><![CDATA[four]]><!-- c --></a><textPath id="tp"><![CDATA[five]]><!-- c --></textPath></text>
         </svg>)");

  ParseWarningSink warnings;
  auto result = SVGParser::ParseSVG(source, warnings);
  ASSERT_THAT(result, NoParseError());

  SVGDocument document = result.result();
  EXPECT_EQ(document.querySelector("#text")->cast<SVGTextElement>().textContent(),
            "onetwothreefourfive");
  EXPECT_EQ(document.querySelector("#span")->cast<SVGTSpanElement>().textContent(), "three");
  EXPECT_EQ(document.querySelector("#link")->cast<SVGAElement>().textContent(), "four");
  EXPECT_EQ(document.querySelector("#tp")->cast<SVGTextPathElement>().textContent(), "five");
}

TEST(SVGParser, SubDocumentParseErrorsReportedAsWarnings) {
  // data URI decodes to "<notsvg/>", which fails SVG parsing inside the sub-document callback.
  const std::string_view source(
      R"(<svg xmlns="http://www.w3.org/2000/svg">
           <image href="data:image/svg+xml;base64,PG5vdHN2Zy8+" width="10" height="10"/>
         </svg>)");

  ParseWarningSink parseWarnings;
  auto result = SVGParser::ParseSVG(source, parseWarnings);
  ASSERT_THAT(result, NoParseError());

  ParseWarningSink renderWarnings;
  SVGDocument document = result.result();
  RendererUtils::prepareDocumentForRendering(document, /*verbose*/ false, renderWarnings);

  EXPECT_THAT(
      renderWarnings.warnings(),
      testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                       testing::HasSubstr("Unexpected element <notsvg> at root"))));
}

TEST(SVGParser, SecureStaticModeParsesDataSubDocuments) {
  const std::string_view source(
      R"(<svg xmlns="http://www.w3.org/2000/svg">
           <image href="data:image/svg+xml;base64,PG5vdHN2Zy8+" width="10" height="10"/>
         </svg>)");

  SVGDocument::Settings settings;
  settings.processingMode = ProcessingMode::SecureStatic;

  ParseWarningSink parseWarnings;
  auto result =
      SVGParser::ParseSVG(source, parseWarnings, SVGParser::Options(), std::move(settings));
  ASSERT_THAT(result, NoParseError());

  ParseWarningSink renderWarnings;
  SVGDocument document = result.result();
  RendererUtils::prepareDocumentForRendering(document, /*verbose*/ false, renderWarnings);

  EXPECT_THAT(
      renderWarnings.warnings(),
      testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                       testing::HasSubstr("Unexpected element <notsvg> at root"))));
}

namespace {

FontSourceVerdict AcceptAnyFont(const css::FontFaceSource& /*source*/) {
  return FontSourceVerdict::Font;
}

std::string SvgDataUrl(std::string_view source) {
  constexpr char kHex[] = "0123456789ABCDEF";
  std::string result = "data:image/svg+xml,";
  for (const unsigned char byte : source) {
    result += '%';
    result += kHex[byte >> 4];
    result += kHex[byte & 15];
  }
  return result;
}

std::string SvgImageDocument(std::string_view uri) {
  return "<svg xmlns='http://www.w3.org/2000/svg'><image id='image' href='" + std::string(uri) +
         "' width='8' height='8'/></svg>";
}

class NestedSvgOptionsTest : public testing::TestWithParam<ProcessingMode> {
protected:
  ParseResult<SVGDocument> parseParent(std::string_view uri, SVGParser::Options options = {},
                                       SVGDocument::Settings settings = {}) {
    settings.processingMode = GetParam();
    return SVGParser::ParseSVG(SvgImageDocument(uri), warnings_, options, std::move(settings));
  }

  SVGDocumentHandle loadChild(SVGDocument& document) {
    const DocumentWriteAccess access = document.writeAccess();
    document.registry().ctx().get<components::ResourceManagerContext>().loadResources(
        warnings_, AcceptAnyFont);
    auto image = document.querySelector("#image");
    if (!image) {
      ADD_FAILURE() << "The parent image must survive parsing";
      return {};
    }
    const auto* loaded = image->entityHandle().try_get<components::LoadedSVGImageComponent>();
    return loaded ? loaded->subDocument : SVGDocumentHandle{};
  }

  ParseWarningSink warnings_;
};

/// Matches warnings that include the one about an unescaped '#' in a `data:` URL.
auto HasUnescapedHashWarning() {
  return testing::Contains(testing::Field("reason", &ParseDiagnostic::reason,
                                          testing::HasSubstr("must be written as '%23'")));
}

/// An unescaped '#' ends the data, which leaves a document that does not parse.
TEST_P(NestedSvgOptionsTest, DataChildEndsAtTheFirstHash) {
  const std::string start =
      "data:image/svg+xml,%3Csvg xmlns=%22http://www.w3.org/2000/svg%22%3E%3Crect fill=%22";
  const std::string end = "0f0%22/%3E%3C/svg%3E";

  auto escaped = parseParent(start + "%23" + end + "#fragment");
  ASSERT_THAT(escaped, NoParseError());
  EXPECT_TRUE(loadChild(escaped.result()));
  EXPECT_THAT(warnings_.warnings(), testing::Not(HasUnescapedHashWarning()));

  auto unescaped = parseParent(start + "#" + end);
  ASSERT_THAT(unescaped, NoParseError());
  EXPECT_FALSE(loadChild(unescaped.result()));
  EXPECT_THAT(warnings_.warnings(), HasUnescapedHashWarning());
}

/// Without a comma before the '#' there is no data at all.
TEST_P(NestedSvgOptionsTest, DataChildWithHashBeforeTheComma) {
  auto parent =
      parseParent("data:image/svg+xml#,%3Csvg xmlns=%22http://www.w3.org/2000/svg%22/%3E");
  ASSERT_THAT(parent, NoParseError());
  EXPECT_FALSE(loadChild(parent.result()));
  EXPECT_THAT(warnings_.warnings(), HasUnescapedHashWarning());
}

TEST_P(NestedSvgOptionsTest, TreeNodeLimitAppliesToDataChild) {
  const std::string uri =
      SvgDataUrl("<svg xmlns='http://www.w3.org/2000/svg'><rect/><circle/></svg>");
  SVGParser::Options options;
  options.maximumTreeNodes = 2;
  auto parent = parseParent(uri, options);
  ASSERT_THAT(parent, NoParseError());
  EXPECT_FALSE(loadChild(parent.result()));
  EXPECT_THAT(warnings_.warnings(),
              testing::Contains(
                  testing::Field(&ParseDiagnostic::reason, testing::HasSubstr("element count"))));
  auto unrestricted = parseParent(uri);
  ASSERT_THAT(unrestricted, NoParseError());
  EXPECT_TRUE(loadChild(unrestricted.result()));
}

TEST_P(NestedSvgOptionsTest, TreeDepthLimitAppliesToDataChild) {
  const std::string uri =
      SvgDataUrl("<svg xmlns='http://www.w3.org/2000/svg'><g><rect/></g></svg>");
  SVGParser::Options options;
  options.maximumTreeDepth = 2;
  auto parent = parseParent(uri, options);
  ASSERT_THAT(parent, NoParseError());
  EXPECT_FALSE(loadChild(parent.result()));
  EXPECT_THAT(warnings_.warnings(), testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                                                     testing::HasSubstr("depth"))));
  auto unrestricted = parseParent(uri);
  ASSERT_THAT(unrestricted, NoParseError());
  EXPECT_TRUE(loadChild(unrestricted.result()));
}

TEST_P(NestedSvgOptionsTest, ExpandedInputLimitAppliesToDataChild) {
  // SVGZ expands to a namespace-qualified SVG containing 1024 'A' bytes in a desc element.
  constexpr std::string_view kUri =
      "data:image/svg+xml;base64,"
      "H4sIAAAAAAAC/7MpLktXqMjNySu2Vc8oKSmw0tcvLy/XKzfWyy9K1zcyMDDQB6pQt7NJSS1OtnMcBaNg"
      "FIxYYKMPLgZsQGWCHQCOY7VtOwQAAA==";
  SVGParser::Options options;
  options.maximumInputSize = 512;
  ASSERT_LT(SvgImageDocument(kUri).size(), options.maximumInputSize);
  auto parent = parseParent(kUri, options);
  ASSERT_THAT(parent, NoParseError());
  EXPECT_FALSE(loadChild(parent.result()));
  EXPECT_THAT(warnings_.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("maximum input size"))));
  auto unrestricted = parseParent(kUri);
  ASSERT_THAT(unrestricted, NoParseError());
  EXPECT_TRUE(loadChild(unrestricted.result()));
}

TEST_P(NestedSvgOptionsTest, ContentProjectionLimitAppliesToDataChild) {
  const std::string uri = SvgDataUrl(
      "<svg xmlns='http://www.w3.org/2000/svg'><text id='t'>one<![CDATA[two]]></text></svg>");
  SVGParser::Options options;
  options.maximumContentProjectionChunks = 1;
  auto parent = parseParent(uri, options);
  ASSERT_THAT(parent, NoParseError());
  auto childHandle = loadChild(parent.result());
  ASSERT_TRUE(childHandle);
  auto child = SVGDocument::CreateFromHandle(childHandle);
  const DocumentReadAccess access = child.readAccess();
  ASSERT_TRUE(child.querySelector("#t"));
  // Text stays in the XML tree even when the projected TextComponent is rejected.
  EXPECT_THAT(child.querySelector("#t")->cast<SVGTextElement>().textContent(),
              testing::Eq("onetwo"));
  const auto* projectedText =
      child.querySelector("#t")->entityHandle().try_get<components::TextComponent>();
  if (projectedText != nullptr) {
    EXPECT_THAT(projectedText->text, testing::IsEmpty());
  }
  EXPECT_TRUE(child.registry()
                  .ctx()
                  .get<components::ParsedPayloadResourceBudget>()
                  .securityStats()
                  .rejected);
  EXPECT_THAT(warnings_.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("content-projection budget"))));
}

TEST_P(NestedSvgOptionsTest, LocalPayloadLimitSurvivesLargerSuppliedFamily) {
  const std::string uri = SvgDataUrl("<svg xmlns='http://www.w3.org/2000/svg'><style>" +
                                     std::string(128, ' ') + "rect { fill: green; }</style></svg>");
  SVGParser::Options options;
  options.maximumParsedPayloadSize = 64 * 1024;
  auto family = std::make_shared<components::DocumentResourceFamilyBudget>();
  SVGDocument::Settings settings;
  settings.resourceFamilyBudget = family;
  auto parent = parseParent(uri, options, std::move(settings));
  ASSERT_THAT(parent, NoParseError());
  EXPECT_FALSE(parent.result()
                   .registry()
                   .ctx()
                   .get<components::ParsedPayloadResourceBudget>()
                   .securityStats()
                   .rejected);
  auto childHandle = loadChild(parent.result());
  ASSERT_TRUE(childHandle);
  auto child = SVGDocument::CreateFromHandle(childHandle);
  const DocumentReadAccess access = child.readAccess();
  EXPECT_EQ(child.registry().ctx().get<components::DocumentResourceFamilyContext>().budget, family);
  EXPECT_TRUE(child.registry()
                  .ctx()
                  .get<components::ParsedPayloadResourceBudget>()
                  .securityStats()
                  .rejected);
  EXPECT_THAT(warnings_.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("parsed-payload budget"))));
}

TEST_P(NestedSvgOptionsTest, LimitSnapshotReachesGrandchild) {
  const std::string grandchild = "<svg xmlns='http://www.w3.org/2000/svg'><rect/><circle/></svg>";
  const std::string childSource = SvgImageDocument(SvgDataUrl(grandchild));
  SVGParser::Options options;
  options.maximumTreeNodes = 2;
  auto parent = parseParent(SvgDataUrl(childSource), options);
  ASSERT_THAT(parent, NoParseError());
  options.maximumTreeNodes = SVGParser::kDefaultMaximumTreeNodes;
  auto childHandle = loadChild(parent.result());
  ASSERT_TRUE(childHandle);
  auto child = SVGDocument::CreateFromHandle(childHandle);
  EXPECT_FALSE(loadChild(child));
  EXPECT_THAT(warnings_.warnings(),
              testing::Contains(
                  testing::Field(&ParseDiagnostic::reason, testing::HasSubstr("element count"))));
}

TEST_P(NestedSvgOptionsTest, FeatureAndAttributeOptionsReachGrandchild) {
  const std::string grandchild =
      "<svg xmlns='http://www.w3.org/2000/svg'><animate id='a' attributeName='x'/>"
      "<rect id='r' user-attribute='value'/></svg>";
  SVGParser::Options options;
  options.enableExperimental = true;
  options.disableUserAttributes = true;
  auto parent = parseParent(SvgDataUrl(SvgImageDocument(SvgDataUrl(grandchild))), options);
  ASSERT_THAT(parent, NoParseError());
  auto childHandle = loadChild(parent.result());
  ASSERT_TRUE(childHandle);
  auto child = SVGDocument::CreateFromHandle(childHandle);
  auto grandchildHandle = loadChild(child);
  ASSERT_TRUE(grandchildHandle);
  auto nested = SVGDocument::CreateFromHandle(grandchildHandle);
  ASSERT_TRUE(nested.querySelector("#a"));
  EXPECT_EQ(nested.querySelector("#a")->type(), ElementType::Animate);
  ASSERT_TRUE(nested.querySelector("#r"));
  EXPECT_EQ(nested.querySelector("#r")->getAttribute("user-attribute"), std::nullopt);
}

TEST_P(NestedSvgOptionsTest, DataChildForeignNamespaceAttributesAreRetainedWithoutDiagnostics) {
  const std::string child =
      "<svg xmlns='http://www.w3.org/2000/svg' xmlns:app='https://example.invalid/ns/app/0'>"
      "<rect id='r' app:origin='1 2' width='4' height='4'/></svg>";
  auto parent = parseParent(SvgDataUrl(child));
  ASSERT_THAT(parent, NoParseError());
  auto childHandle = loadChild(parent.result());
  ASSERT_TRUE(childHandle);

  EXPECT_THAT(warnings_.warnings(), ElementsAre());
  auto nested = SVGDocument::CreateFromHandle(childHandle);
  EXPECT_THAT(
      nested.querySelector("#r").value().getAttribute(xml::XMLQualifiedNameRef("app", "origin")),
      testing::Optional(RcString("1 2")));
}

TEST_P(NestedSvgOptionsTest, InlineParentDoesNotMakeDataChildInline) {
  SVGParser::Options options;
  options.parseAsInlineSVG = true;
  auto parent = parseParent(SvgDataUrl("<svg><rect/></svg>"), options);
  ASSERT_THAT(parent, NoParseError());
  EXPECT_FALSE(loadChild(parent.result()));
  EXPECT_THAT(warnings_.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("empty namespace URI"))));
}

TEST_P(NestedSvgOptionsTest, ImageDocumentsAreConcurrentInEitherParentMode) {
  constexpr ThreadingMode kImageMode =
      kThreadingEnabled ? ThreadingMode::ConcurrentDom : ThreadingMode::SingleThreaded;
  const std::string middle =
      SvgImageDocument(SvgDataUrl("<svg xmlns='http://www.w3.org/2000/svg'/>"));
  for (const ThreadingMode parentMode : {ThreadingMode::SingleThreaded, kImageMode}) {
    SCOPED_TRACE(static_cast<int>(parentMode));
    auto parent = parseParent(SvgDataUrl(middle));
    ASSERT_THAT(parent, NoParseError());
    parent.result().setThreadingMode(parentMode);
    const SVGDocumentHandle childHandle = loadChild(parent.result());
    ASSERT_THAT(childHandle, testing::NotNull());
    auto child = SVGDocument::CreateFromHandle(childHandle);
    const SVGDocumentHandle nestedHandle = loadChild(child);
    ASSERT_THAT(nestedHandle, testing::NotNull());
    EXPECT_THAT(parent.result().threadingMode(), testing::Eq(parentMode));
    EXPECT_THAT(child.threadingMode(), testing::Eq(kImageMode));
    EXPECT_THAT(nestedHandle->threadingMode(), testing::Eq(kImageMode));
  }
}

/// SPEC: SVG Integration, section 2: an embedded document runs no scripts or animations and loads
/// nothing, also if its parent does.
TEST_P(NestedSvgOptionsTest, EmbeddedDocumentsAreSecureStaticInEveryParentMode) {
  const std::string middle =
      SvgImageDocument(SvgDataUrl("<svg xmlns='http://www.w3.org/2000/svg'/>"));
  auto parent = parseParent(SvgDataUrl(middle));
  ASSERT_THAT(parent, NoParseError());
  const auto processingMode = [](const SVGDocument& document) {
    const DocumentReadAccess access = document.readAccess();
    return access.registry().ctx().get<components::ResourceManagerContext>().processingMode();
  };
  EXPECT_THAT(processingMode(parent.result()), testing::Eq(GetParam()));

  const SVGDocumentHandle childHandle = loadChild(parent.result());
  ASSERT_THAT(childHandle, testing::NotNull());
  auto child = SVGDocument::CreateFromHandle(childHandle);
  EXPECT_THAT(processingMode(child), testing::Eq(ProcessingMode::SecureStatic));

  const SVGDocumentHandle nestedHandle = loadChild(child);
  ASSERT_THAT(nestedHandle, testing::NotNull());
  EXPECT_THAT(processingMode(SVGDocument::CreateFromHandle(nestedHandle)),
              testing::Eq(ProcessingMode::SecureStatic));
}

INSTANTIATE_TEST_SUITE_P(ProcessingModes, NestedSvgOptionsTest,
                         testing::Values(ProcessingMode::DynamicInteractive,
                                         ProcessingMode::SecureStatic,
                                         ProcessingMode::SecureAnimated));

TEST(SVGParser, PrettyPrintedLargeDocumentsParseWithDefaultOptions) {
  for (const int rectCount : {5'000, 10'000}) {
    std::string svg = "<svg xmlns=\"http://www.w3.org/2000/svg\">\n";
    svg.reserve(static_cast<std::size_t>(rectCount) * 14 + 64);
    for (int i = 0; i < rectCount; ++i) {
      svg += "  <rect/>\n";
    }
    svg += "</svg>\n";

    ParseWarningSink warnings;
    const auto result = SVGParser::ParseSVG(svg, warnings);
    ASSERT_THAT(result, NoParseError()) << "rectCount=" << rectCount;
    int counted = 0;
    for (auto child = result.result().svgElement().firstChild(); child;
         child = child->nextSibling()) {
      ++counted;
    }
    EXPECT_EQ(counted, rectCount);
  }
}

TEST(SVGParser, TwoThousandBuiltInAndNumericEntitiesParseWithDefaultOptions) {
  std::string svg = "<svg xmlns=\"http://www.w3.org/2000/svg\"><title>";
  for (int i = 0; i < 1'200; ++i) {
    svg += "&amp;&#45;";
  }
  svg += "</title></svg>";

  ParseWarningSink warnings;
  const auto result = SVGParser::ParseSVG(svg, warnings);
  ASSERT_THAT(result, NoParseError());
}

TEST(SVGParser, ParseXMLDocumentRejectsFloodOfDiscardedNonElementNodes) {
  xml::XMLDocument xmlDocument;
  xml::XMLNode svg = xml::XMLNode::CreateElementNode(xmlDocument, "svg");
  svg.setAttribute("xmlns", "http://www.w3.org/2000/svg");
  xmlDocument.root().appendChild(svg);
  for (int i = 0; i < 20; ++i) {
    svg.appendChild(xml::XMLNode::CreateDataNode(xmlDocument, " "));
  }

  SVGParser::Options options;
  options.maximumTreeNodes = 4;
  ParseWarningSink warnings;
  EXPECT_THAT(SVGParser::ParseXMLDocument(std::move(xmlDocument), warnings, options),
              ParseErrorIs(testing::HasSubstr("tree-node count")));
}

TEST(SVGParser, XLinkHrefMatchesByNamespaceUri) {
  {
    const std::string_view source(
        R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xl="http://www.w3.org/1999/xlink">
             <rect id="a" width="4" height="4"/>
             <use xl:href="#a"/>
           </svg>)");
    ParseWarningSink warnings;
    auto documentResult = SVGParser::ParseSVG(source, warnings);
    ASSERT_THAT(documentResult, NoParseError());
    EXPECT_THAT(warnings.warnings(), ElementsAre());

    const SVGElement use = documentResult.result().querySelector("use").value();
    EXPECT_THAT(use.getAttribute(xml::XMLQualifiedNameRef("xl", "href")),
                testing::Optional(RcString("#a")));
    EXPECT_EQ(use.cast<SVGUseElement>().href(), RcString("#a"));
  }

  {
    const std::string_view unbound(
        R"(<svg xmlns="http://www.w3.org/2000/svg">
             <rect id="a" width="4" height="4"/>
             <use xlink:href="#a"/>
           </svg>)");
    ParseWarningSink warnings;
    auto documentResult = SVGParser::ParseSVG(unbound, warnings);
    ASSERT_THAT(documentResult, NoParseError());
    EXPECT_THAT(warnings.warnings(),
                testing::Contains(ParseErrorIs(testing::HasSubstr("undeclared namespace prefix"))));

    const SVGElement use = documentResult.result().querySelector("use").value();
    EXPECT_EQ(use.cast<SVGUseElement>().href(), RcString());
  }

  {
    const std::string_view wrongUri(
        R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="urn:example:not-xlink">
             <rect id="a" width="4" height="4"/>
             <use xlink:href="#a"/>
           </svg>)");
    ParseWarningSink warnings;
    auto documentResult = SVGParser::ParseSVG(wrongUri, warnings);
    ASSERT_THAT(documentResult, NoParseError());
    EXPECT_THAT(warnings.warnings(), ElementsAre());

    const SVGElement use = documentResult.result().querySelector("use").value();
    EXPECT_EQ(use.cast<SVGUseElement>().href(), RcString());
  }

  {
    const std::string_view precedence(
        R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xl="http://www.w3.org/1999/xlink">
             <rect id="a" width="4" height="4"/>
             <rect id="b" width="4" height="4"/>
             <use id="u1" xl:href="#a" href="#b"/>
             <use id="u2" href="#b" xl:href="#a"/>
           </svg>)");
    ParseWarningSink warnings;
    auto documentResult = SVGParser::ParseSVG(precedence, warnings);
    ASSERT_THAT(documentResult, NoParseError());
    EXPECT_THAT(warnings.warnings(), ElementsAre());

    for (const char* id : {"#u1", "#u2"}) {
      const SVGElement use = documentResult.result().querySelector(id).value();
      EXPECT_EQ(use.cast<SVGUseElement>().href(), RcString("#b"));
    }
  }
}

TEST(SVGParser, NamespaceEditReconcilesComponentBackedHrefs) {
  ParseWarningSink warnings;
  auto viewResult = source::SourceView::Open(
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xl="http://www.w3.org/1999/xlink">
           <defs>
             <rect id="target" width="4" height="4"/>
             <linearGradient id="base"/>
             <linearGradient id="grad" xl:href="#base"/>
             <filter id="flt"><feImage id="fe" xl:href="fx.png"/></filter>
           </defs>
           <image id="img" xl:href="picture.png"/>
           <image id="plain-img" href="plain.png" xl:href="xlink.png"/>
           <use id="u" xl:href="#target"/>
         </svg>)",
      warnings);
  ASSERT_THAT(viewResult, NoParseError());
  source::SourceView view = std::move(viewResult).result();
  SVGDocument& document = view.document();

  const auto img = document.querySelector("#img")->cast<SVGImageElement>();
  const auto plainImg = document.querySelector("#plain-img")->cast<SVGImageElement>();
  const auto use = document.querySelector("#u")->cast<SVGUseElement>();
  const auto grad = document.querySelector("#grad")->cast<SVGLinearGradientElement>();
  const auto feHandle = document.querySelector("#fe")->entityHandle();
  const auto expectFeImageHref = [&](std::string_view href) {
    if (BuildHasFilters()) {
      EXPECT_EQ(feHandle.get<components::FEImageComponent>().href, href);
      const auto* image = feHandle.try_get<components::ImageComponent>();
      EXPECT_EQ(image ? image->href : RcString(), href);
      EXPECT_EQ(image == nullptr, href.empty());
    }
  };

  EXPECT_EQ(img.href(), RcString("picture.png"));
  EXPECT_EQ(plainImg.href(), RcString("plain.png"));
  EXPECT_EQ(use.href(), RcString("#target"));
  EXPECT_THAT(grad.href(), testing::Optional(RcString("#base")));
  expectFeImageHref("fx.png");

  const auto replaceNamespaceDecl = [&](std::string_view current, std::string_view replacement) {
    const std::size_t pos = view.sourceText().find(current);
    ASSERT_NE(pos, std::string_view::npos) << current;
    const source::SourceEditResult edit = view.applyEdit(source::SourceEdit{
        .start = pos,
        .end = pos + current.size(),
        .replacement = std::string(replacement),
        .expectedVersion = view.sourceVersion(),
    });
    ASSERT_EQ(edit.diagnostic, std::nullopt);
  };

  constexpr std::string_view kXLinkDecl = R"(xmlns:xl="http://www.w3.org/1999/xlink")";
  constexpr std::string_view kOtherDecl = R"(xmlns:xl="urn:example:not-xlink")";

  // Removing xmlns:xl clears every component-backed XLink href while keeping plain href.
  replaceNamespaceDecl(kXLinkDecl, "");
  EXPECT_EQ(img.href(), RcString());
  EXPECT_EQ(plainImg.href(), RcString("plain.png"));
  EXPECT_EQ(use.href(), RcString());
  EXPECT_EQ(grad.href(), std::nullopt);
  expectFeImageHref("");

  // Rebinding xmlns:xl back to the XLink URI restores every component-backed href.
  {
    const std::size_t insertPos = view.sourceText().find('>');
    ASSERT_NE(insertPos, std::string_view::npos);
    const source::SourceEditResult restore = view.applyEdit(source::SourceEdit{
        .start = insertPos,
        .end = insertPos,
        .replacement = std::string(" ") + std::string(kXLinkDecl),
        .expectedVersion = view.sourceVersion(),
    });
    ASSERT_EQ(restore.diagnostic, std::nullopt);
  }
  EXPECT_EQ(img.href(), RcString("picture.png"));
  EXPECT_EQ(plainImg.href(), RcString("plain.png"));
  EXPECT_EQ(use.href(), RcString("#target"));
  EXPECT_THAT(grad.href(), testing::Optional(RcString("#base")));
  expectFeImageHref("fx.png");

  // Rebinding xmlns:xl to a non-XLink URI clears them again while keeping plain href.
  replaceNamespaceDecl(kXLinkDecl, kOtherDecl);
  EXPECT_EQ(img.href(), RcString());
  EXPECT_EQ(plainImg.href(), RcString("plain.png"));
  EXPECT_EQ(use.href(), RcString());
  EXPECT_EQ(grad.href(), std::nullopt);
  expectFeImageHref("");
}

TEST(SVGParser, WellFormednessErrorsEmitWarnings) {
  const auto warningsFor = [](std::string_view source) {
    ParseWarningSink warnings;
    const auto result = SVGParser::ParseSVG(source, warnings);
    EXPECT_THAT(result, NoParseError()) << source;
    return warnings.warnings();
  };

  EXPECT_THAT(
      warningsFor(
          R"(<svg xmlns="http://www.w3.org/2000/svg"><rect fill="red" fill="blue"/></svg>)"),
      testing::Contains(ParseErrorIs(testing::HasSubstr("Duplicate attribute"))));
  EXPECT_THAT(
      warningsFor(R"(<svg xmlns="http://www.w3.org/2000/svg"><text>&unknown;</text></svg>)"),
      testing::Contains(ParseErrorIs(testing::HasSubstr("Undeclared entity"))));
  EXPECT_THAT(warningsFor(R"(<svg xmlns="http://www.w3.org/2000/svg"><text>AT&T</text></svg>)"),
              testing::Contains(ParseErrorIs(testing::HasSubstr("Malformed entity"))));
  EXPECT_THAT(warningsFor(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect data-x="a<b"/></svg>)"),
              testing::Contains(ParseErrorIs(testing::HasSubstr("contains '<'"))));
  EXPECT_THAT(warningsFor(R"(<svg xmlns="http://www.w3.org/2000/svg"><!-- a -- b --></svg>)"),
              testing::Contains(ParseErrorIs(testing::HasSubstr("contains '--'"))));
  EXPECT_THAT(warningsFor(R"(<svg xmlns="http://www.w3.org/2000/svg"><text>a ]]> b</text></svg>)"),
              testing::Contains(ParseErrorIs(testing::HasSubstr("contains ']]>'"))));
  EXPECT_THAT(warningsFor(R"(<svg xmlns="http://www.w3.org/2000/svg"><rect x="1"y="2"/></svg>)"),
              testing::Contains(ParseErrorIs(testing::HasSubstr("whitespace between attributes"))));
  EXPECT_THAT(
      warningsFor(R"(<!DOCTYPE svg><!DOCTYPE svg><svg xmlns="http://www.w3.org/2000/svg"/>)"),
      testing::Contains(ParseErrorIs(testing::HasSubstr("Duplicate DOCTYPE"))));
  EXPECT_THAT(warningsFor(R"(<svg xmlns="http://www.w3.org/2000/svg"><!DOCTYPE svg></svg>)"),
              testing::Contains(ParseErrorIs(testing::HasSubstr("DOCTYPE"))));
  EXPECT_THAT(warningsFor(R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xml="urn:wrong"/>)"),
              testing::Contains(ParseErrorIs(testing::HasSubstr("xml"))));
  EXPECT_THAT(warningsFor(R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xmlns="urn:wrong"/>)"),
              testing::Contains(ParseErrorIs(testing::HasSubstr("xmlns"))));
  EXPECT_THAT(warningsFor(R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:p=""/>)"),
              testing::Contains(ParseErrorIs(testing::HasSubstr("empty"))));
}

TEST(SVGParser, LargeImageDataUrlFitsDefaultParsedPayloadBudget) {
  constexpr std::size_t kPayloadBytes = 2u * 1024u * 1024u;
  const std::string dataUrl = "data:image/png;base64," + std::string(kPayloadBytes, 'A');
  const std::string source = R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="32">)"
                             R"(<image id="img" x="10" y="20" width="64" height="32" href=")" +
                             dataUrl + R"("/></svg>)";

  ParseWarningSink warnings;
  auto result = SVGParser::ParseSVG(source, warnings);
  ASSERT_THAT(result, NoParseError());
  EXPECT_THAT(warnings.warnings(),
              testing::Not(testing::Contains(testing::Field(
                  &ParseDiagnostic::reason, testing::HasSubstr("parsed-payload budget")))));

  const auto* budget =
      result.result().registry().ctx().find<components::ParsedPayloadResourceBudget>();
  ASSERT_THAT(budget, testing::NotNull());
  EXPECT_THAT(budget->securityStats().rejected, testing::IsFalse());
  EXPECT_THAT(
      budget->securityStats().attributeBytes,
      testing::AllOf(testing::Gt(dataUrl.size()), testing::Lt(std::size_t{16} * 1024 * 1024)));

  const std::optional<SVGElement> element = result.result().querySelector("#img");
  ASSERT_THAT(element, testing::Optional(testing::_));
  const SVGImageElement image = element->cast<SVGImageElement>();
  EXPECT_THAT(image.x(), testing::Eq(Lengthd(10)));
  EXPECT_THAT(image.y(), testing::Eq(Lengthd(20)));
  EXPECT_THAT(image.width(), testing::Optional(Lengthd(64)));
  EXPECT_THAT(image.height(), testing::Optional(Lengthd(32)));
  EXPECT_THAT(image.href().size(), testing::Eq(dataUrl.size()));
}

TEST(SVGParser, XLinkDataUrlUsesLinearBudgetAndKeepsBounds) {
  constexpr std::size_t kPayloadBytes = 2u * 1024u * 1024u;
  const std::string dataUrl = "  DATA:image/png;base64," + std::string(kPayloadBytes, 'A');
  const std::string source =
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">)"
      R"(<image id="img" width="12" height="8" xlink:href=")" +
      dataUrl + R"("/></svg>)";

  ParseWarningSink warnings;
  auto result = SVGParser::ParseSVG(source, warnings);
  ASSERT_THAT(result, NoParseError());
  EXPECT_THAT(warnings.warnings(),
              testing::Not(testing::Contains(testing::Field(
                  &ParseDiagnostic::reason, testing::HasSubstr("parsed-payload budget")))));
  const auto* budget =
      result.result().registry().ctx().find<components::ParsedPayloadResourceBudget>();
  ASSERT_THAT(budget, testing::NotNull());
  EXPECT_THAT(budget->securityStats().rejected, testing::IsFalse());
  const std::optional<SVGElement> element = result.result().querySelector("#img");
  ASSERT_THAT(element, testing::Optional(testing::_));
  const SVGImageElement image = element->cast<SVGImageElement>();
  EXPECT_THAT(image.width(), testing::Optional(Lengthd(12)));
  EXPECT_THAT(image.height(), testing::Optional(Lengthd(8)));

  // Linear accounting still enforces maximumParsedPayloadSize for oversized data URLs.
  SVGParser::Options tightOptions;
  tightOptions.maximumParsedPayloadSize = std::size_t{64} * 1024;
  const std::string oversizedDataUrl =
      "data:image/png;base64," + std::string(std::size_t{32} * 1024, 'A');
  const std::string oversizedSource =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><image id="img" width="12" href=")" +
      oversizedDataUrl + R"("/></svg>)";
  ParseWarningSink tightWarnings;
  auto rejected = SVGParser::ParseSVG(oversizedSource, tightWarnings, tightOptions);
  ASSERT_THAT(rejected, NoParseError());
  const auto* tightBudget =
      rejected.result().registry().ctx().find<components::ParsedPayloadResourceBudget>();
  ASSERT_THAT(tightBudget, testing::NotNull());
  EXPECT_THAT(tightBudget->securityStats().rejected, testing::IsTrue());
  EXPECT_THAT(tightWarnings.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("parsed-payload budget"))));

  // Expanding/non-data href attributes keep the 64x estimate.
  const std::string externalUrl = "https://example.invalid/" + std::string(2u * 1024u, 'a');
  const std::string externalSource =
      R"(<svg xmlns="http://www.w3.org/2000/svg"><image id="img" width="12" href=")" + externalUrl +
      R"("/></svg>)";
  ParseWarningSink externalWarnings;
  auto externalRejected = SVGParser::ParseSVG(externalSource, externalWarnings, tightOptions);
  ASSERT_THAT(externalRejected, NoParseError());
  const auto* externalBudget =
      externalRejected.result().registry().ctx().find<components::ParsedPayloadResourceBudget>();
  ASSERT_THAT(externalBudget, testing::NotNull());
  EXPECT_THAT(externalBudget->securityStats().rejected, testing::IsTrue());
  EXPECT_THAT(externalWarnings.warnings(),
              testing::Contains(testing::Field(&ParseDiagnostic::reason,
                                               testing::HasSubstr("parsed-payload budget"))));
}

}  // namespace

}  // namespace donner::svg::parser
