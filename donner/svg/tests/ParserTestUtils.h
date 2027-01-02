#pragma once

#include <gmock/gmock.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>
#include <vector>

#include "donner/base/ParseResult.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/svg/ElementType.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGDocumentHandle.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/parser/SVGParser.h"

namespace donner::svg {

/// The default size of SVG images instantiated by \ref instantiateSubtree, \ref
/// instantiateSubtreeElement, or \ref instantiateSubtreeElementAs.
static constexpr Vector2i kTestSvgDefaultSize = {16, 16};

SVGDocument instantiateSubtree(std::string_view str, const parser::SVGParser::Options& options = {},
                               const Vector2i& size = kTestSvgDefaultSize);

/// Parses an SVG file that a document refers to. Returns `std::nullopt` if that fails.
using SvgFileParser = std::function<std::optional<SVGDocumentHandle>(
    const std::vector<uint8_t>& content, ParseWarningSink& warnings)>;

/**
 * Parse \p source into a document that parses the SVG files that it refers to with \p parseFile.
 * Donner's own parser gives such files no resource loader, and no access to their documents, so
 * tests that need either use this.
 *
 * @param source SVG source of the document.
 * @param warnings Sink to collect warnings of \p source.
 * @param settings Settings of the document.
 * @param parseFile Parser of the files.
 */
ParseResult<SVGDocument> ParseSvgWithFileParser(std::string_view source, ParseWarningSink& warnings,
                                                SVGDocument::Settings settings,
                                                SvgFileParser parseFile);

/// The type of an element that is created as \p type, which is \ref ElementType::Unknown for the
/// filter elements in a build without filters.
ElementType TypeInThisBuild(ElementType type);

/// Whether this build has filter elements.
inline bool BuildHasFilters() {
  return TypeInThisBuild(ElementType::Filter) == ElementType::Filter;
}

/// Skips the current test in a build without filters.
#define DONNER_SKIP_UNLESS_FILTERS_BUILT_IN()      \
  do {                                             \
    if (!::donner::svg::BuildHasFilters()) {       \
      GTEST_SKIP() << "This build has no filters"; \
    }                                              \
  } while (false)

template <typename ElementT = SVGElement>
struct ParsedFragment {
  SVGDocument document;
  ElementT element;

  operator ElementT() { return element; }
  ElementT* const operator->() { return &element; }
};

ParsedFragment<> instantiateSubtreeElement(std::string_view str,
                                           const parser::SVGParser::Options& options = {},
                                           Vector2i size = kTestSvgDefaultSize);

template <typename ElementT>
ParsedFragment<ElementT> instantiateSubtreeElementAs(std::string_view str,
                                                     const parser::SVGParser::Options& options = {},
                                                     Vector2i size = kTestSvgDefaultSize) {
  auto result = instantiateSubtreeElement(str, options, size);

  return ParsedFragment<ElementT>{std::move(result.document), result.element.cast<ElementT>()};
};

}  // namespace donner::svg
