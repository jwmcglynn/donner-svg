#pragma once

#include <gmock/gmock.h>

#include <string>

#include "donner/svg/ElementType.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/parser/SVGParser.h"

namespace donner::svg {

/// The default size of SVG images instantiated by \ref instantiateSubtree, \ref
/// instantiateSubtreeElement, or \ref instantiateSubtreeElementAs.
static constexpr Vector2i kTestSvgDefaultSize = {16, 16};

SVGDocument instantiateSubtree(std::string_view str, const parser::SVGParser::Options& options = {},
                               const Vector2i& size = kTestSvgDefaultSize);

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

/// Tag, id and entity of \p element, for test failure messages.
inline std::string DescribeElement(const SVGElement& element) {
  return "<" + element.tagName().toString() + "> id=\"" + element.id().str() + "\" (entity " +
         std::to_string(entt::to_integral(element.entityHandle().entity())) + ")";
}

/// Matches the same element as \p expected, not one that only looks like it.
MATCHER_P(IsElement, expected,
          std::string(negation ? "is not" : "is") + " the element " + DescribeElement(expected)) {
  *result_listener << "which is " << DescribeElement(arg);
  return arg == expected;
}

/// Matches an \ref xml::ApplySourceEditResult whose operation was fully applied.
MATCHER(WasApplied, "") {
  *result_listener << (arg.applied ? "which was applied" : "which was not applied");
  if (arg.diagnostic.has_value()) {
    *result_listener << ", diagnostic " << *arg.diagnostic;
  }
  return arg.applied;
}

}  // namespace donner::svg
