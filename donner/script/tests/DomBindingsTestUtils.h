#pragma once
/// @file

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>

#include "donner/base/DomError.h"
#include "donner/base/Expected.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/script/DomBindings.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGSVGElement.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/source/SourceView.h"

namespace donner::script {

/// Print an error in the message of a failed test.
inline void PrintTo(const ScriptError& error, std::ostream* os) {
  *os << error.type << " in line " << error.line.value_or(0) << ": " << error.message;
}

/// An expression, and its value as text.
struct ExpressionCase {
  std::string_view name;
  std::string_view expression;
  std::string_view expected;
};

/// Get the name of a test with an expression.
inline std::string CaseName(const testing::TestParamInfo<ExpressionCase>& info) {
  return std::string(info.param.name);
}

/// Parse a document with \p contents in its root element.
inline svg::SVGDocument Parse(std::string_view contents, svg::SVGDocument::Settings settings = {}) {
  const std::string source =
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">)" +
      std::string(contents) + "</svg>";
  ParseWarningSink warnings;
  ParseResult<svg::SVGDocument> result =
      svg::parser::SVGParser::ParseSVG(source, warnings, {}, std::move(settings));
  EXPECT_THAT(result, NoParseError());
  return std::move(result).result();
}

/// Limits that end a script at the same place on every computer.
inline ScriptOptions TestOptions() {
  ScriptOptions options;
  options.limits.runTime = std::chrono::hours(1);
  options.limits.timeChecks = 10'000;
  return options;
}

/// Matches an optional error of a type.
inline auto IsError(ScriptErrorType type) {
  return testing::Optional(testing::Field("type", &ScriptError::type, type));
}

/// Runs scripts with one document.
class DomBindingsTest : public testing::Test {
protected:
  void load(std::string_view contents, ScriptOptions options = TestOptions(),
            svg::SVGDocument::Settings settings = {}) {
    document = Parse(contents, std::move(settings));
    bindings = DomBindings::Create(*document, std::move(options));
    ASSERT_THAT(bindings, testing::NotNull());
  }

  std::optional<ScriptError> run(std::string_view code) {
    return bindings->engine().run({.code = code});
  }

  /// Open a view of the source of \ref document.
  svg::source::SourceView openView() {
    Expected<svg::source::SourceView, DomError> view = svg::source::SourceView::Attach(*document);
    EXPECT_TRUE(view.has_value()) << view.error().message;
    return std::move(*view);
  }

  /// Get the value of an expression as text, or the message of its exception.
  std::string evaluate(std::string_view expression) {
    const std::string code = "throw 'value:' + String(" + std::string(expression) + ")";
    const std::optional<ScriptError> error = run(code);
    const std::string message = error ? error->message : "no result";
    return message.starts_with("value:") ? message.substr(6) : message;
  }

  std::optional<svg::SVGDocument> document;
  std::unique_ptr<DomBindings> bindings;
};

}  // namespace donner::script
