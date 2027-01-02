#include "donner/svg/tests/ParserTestUtils.h"

#include "donner/base/ParseWarningSink.h"
#include "donner/svg/FilterElements.h"
#include "donner/svg/SVGSVGElement.h"
#include "donner/svg/components/resources/ResourceManagerContext.h"
#include "donner/svg/parser/SVGParser.h"

namespace donner::svg {

namespace {

static constexpr std::string_view kSuffix("\n</svg>");

}  // namespace

SVGDocument instantiateSubtree(std::string_view str, const parser::SVGParser::Options& options,
                               const Vector2i& size) {
  std::string fileData = std::string(
                             "<svg xmlns=\"http://www.w3.org/2000/svg\" "
                             "xmlns:xlink=\"http://www.w3.org/1999/xlink\" width=\"") +
                         std::to_string(size.x) + "\" height=\"" + std::to_string(size.y) +
                         "\">\n  ";

  fileData.reserve(fileData.size() + str.size() + kSuffix.size() + 1);
  fileData.insert(fileData.end(), str.begin(), str.end());
  fileData.insert(fileData.end(), kSuffix.begin(), kSuffix.end());

  ParseWarningSink warnings;
  auto maybeResult = parser::SVGParser::ParseSVG(fileData, warnings, options);
  if (maybeResult.hasError()) {
    const auto& e = maybeResult.error();
    std::cerr << "Parse Error " << e << "\n";
    return SVGDocument();
  }

  // Set the canvas size, this is needed for computed style calculation to succeed.
  auto& document = maybeResult.result();
  document.setCanvasSize(size.x, size.y);

  return std::move(maybeResult.result());
}

ParseResult<SVGDocument> ParseSvgWithFileParser(std::string_view source, ParseWarningSink& warnings,
                                                SVGDocument::Settings settings,
                                                SvgFileParser parseFile) {
  auto result = parser::SVGParser::ParseSVG(source, warnings, parser::SVGParser::Options(),
                                            std::move(settings));
  if (result.hasResult()) {
    result.result().registry().ctx().get<components::ResourceManagerContext>().setSvgParseCallback(
        std::move(parseFile));
  }
  return result;
}

ElementType TypeInThisBuild(ElementType type) {
  return IsFilterElementFamily(type) && details::FindFilterElementCreator(type) == nullptr
             ? ElementType::Unknown
             : type;
}

ParsedFragment<> instantiateSubtreeElement(std::string_view str,
                                           const parser::SVGParser::Options& options,
                                           Vector2i size) {
  SVGDocument document = instantiateSubtree(str, options, size);

  auto maybeElement = document.svgElement().firstChild();
  if (maybeElement) {
    return ParsedFragment<>{std::move(document), std::move(maybeElement.value())};
  } else {
    UTILS_RELEASE_ASSERT(false && "No element found in subtree.");
  }
}

}  // namespace donner::svg
