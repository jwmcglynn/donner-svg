#pragma once
/// @file

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <string_view>
#include <utility>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/parser/SVGParser.h"

namespace donner::svg::parser {

/// Parses \p input and expects no error.
inline SVGDocument ParseSVG(std::string_view input) {
  ParseWarningSink parseSink;
  auto maybeResult = SVGParser::ParseSVG(input, parseSink);
  EXPECT_THAT(maybeResult, NoParseError());
  return std::move(maybeResult).result();
}

/// \ref ParseSVG with the experimental elements enabled.
inline SVGDocument ParseSVGExperimental(std::string_view input) {
  SVGParser::Options options;
  options.enableExperimental = true;
  ParseWarningSink parseSink;
  auto maybeResult = SVGParser::ParseSVG(input, parseSink, options);
  EXPECT_THAT(maybeResult, NoParseError());
  return std::move(maybeResult).result();
}

/// The element that \p selector finds, as a \p T.
template <typename T>
T QueryElement(SVGDocument& document, const char* selector) {
  auto element = document.querySelector(selector);
  EXPECT_TRUE(element.has_value()) << "Missing: " << selector;
  return element->cast<T>();
}

/// The \p T component of the element that \p selector finds.
template <typename T>
const T& QueryComponent(SVGDocument& document, const char* selector) {
  auto element = document.querySelector(selector);
  EXPECT_TRUE(element.has_value()) << "Missing: " << selector;
  return element->entityHandle().get<T>();
}

}  // namespace donner::svg::parser
