/// @file
/// Every diagnostic points into the text of the source pane, also with a draft in front of it, and
/// it follows its text when the text in front of it changes.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <functional>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>

#include "donner/base/FileOffset.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/ParseResult.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;
using testing::Ne;
using testing::Not;
using testing::StartsWith;

constexpr bool kWhileTyping = true;

const std::string kSource = "<!-- start -->\n" +
                            InSvg(
                                "<circle id=\"first\"/><g id=\"g\"><path/></g>"
                                "<rect id=\"last\" width=\"5\"/>") +
                            "\n<!-- end -->";

/// Makes the tag of the first circle invalid.
const TextEdit kBreakFirst{"id=\"first\"/>", "id=\"first\" broken/>"};

/// The part of \p text that \p diagnostic points to.
std::string MarkedText(std::string_view text, const std::optional<ParseDiagnostic>& diagnostic) {
  if (!diagnostic.has_value()) {
    return "no diagnostic";
  }
  const std::size_t start =
      std::min(diagnostic->range.start.offset.value_or(text.size()), text.size());
  const std::size_t end = std::min(diagnostic->range.end.offset.value_or(text.size()), text.size());
  return std::string(text.substr(start, std::max(start, end) - start));
}

TEST(DiagnosticPlaces, EditThatWaitsForTheWholeTextBehindADraft) {
  const std::string doctype = "<!DOCTYPE svg>";
  SourceView view = OpenView(kSource);
  ASSERT_THAT(ApplyToPane(view, kBreakFirst, kWhileTyping), IsSyntaxDraft());

  const SourceEditResult result = ApplyToPane(view, {"<path/>", doctype + "<path/>"}, kWhileTyping);

  EXPECT_THAT(result, IsSyntaxDraft());
  EXPECT_THAT(MarkedText(view.paneText(), result.diagnostic), Eq(doctype + "<path/>"));
  EXPECT_THAT(result.diagnostic, Eq(view.latestDiagnostic()));
}

TEST(DiagnosticPlaces, EditOverTheSizeLimitBehindADraft) {
  SourceView::Options options;
  options.maximumSourceSize = kSource.size() + 10;
  SourceView view = OpenView(kSource, options);
  ASSERT_THAT(ApplyToPane(view, kBreakFirst, kWhileTyping), IsSyntaxDraft());

  const SourceEditResult result =
      ApplyToPane(view, {"width=\"5\"", "width=\"5\" height=\"10\""}, kWhileTyping);

  EXPECT_THAT(result, IsLimitDraft());
  EXPECT_THAT(MarkedText(view.paneText(), result.diagnostic), Eq("width=\"5\" height=\"10\""));
}

TEST(DiagnosticPlaces, InvalidValueBehindADraft) {
  for (const bool whileTyping : {false, true}) {
    SCOPED_TRACE(whileTyping);
    SourceView view = OpenView(kSource);
    ASSERT_THAT(ApplyToPane(view, kBreakFirst, whileTyping), IsSyntaxDraft());

    const SourceEditResult result = ApplyToPane(view, {"\"5\"", "\"wide\""}, whileTyping);

    EXPECT_THAT(result, IsAccepted());
    EXPECT_THAT(MarkedText(view.paneText(), result.diagnostic), Eq("width=\"wide\""));
  }
}

TEST(DiagnosticPlaces, RefusedEditOfTheAcceptedTextBehindADraft) {
  SourceView view = OpenView(kSource);
  ASSERT_THAT(ApplyToPane(view, kBreakFirst, kWhileTyping), IsSyntaxDraft());
  const std::string pane = view.paneText();
  const std::size_t start = view.sourceText().find("\"5\"");

  const SourceEditResult result = view.applyAcceptedDocumentEdit(start, start + 3, "5");

  EXPECT_THAT(result.accepted, Eq(false));
  EXPECT_THAT(view.paneText(), Eq(pane));
  EXPECT_THAT(MarkedText(pane, result.diagnostic), Eq("\"5\""));
}

struct WarningCase {
  std::string name;
  std::string source;
  /// Text at the place of the warning.
  std::string marked;

  friend std::ostream& operator<<(std::ostream& os, const WarningCase& param) {
    return os << param.name;
  }
};

class XmlWarningTest : public testing::TestWithParam<WarningCase> {};

/// A view reports the warnings about the XML that a document without a view reports.
TEST_P(XmlWarningTest, IsReportedWhenTheViewOpens) {
  const std::string& source = GetParam().source;
  ParseWarningSink expected;
  const auto document = parser::SVGParser::ParseSVG(source, expected);
  ASSERT_FALSE(document.hasError()) << document.error();
  ASSERT_THAT(expected.warnings(), Not(IsEmpty()));

  ParseWarningSink warnings;
  const ParseResult<SourceView> view = SourceView::Open(source, warnings);
  ASSERT_FALSE(view.hasError()) << view.error();
  EXPECT_THAT(warnings.warnings(), Eq(expected.warnings()));
  EXPECT_THAT(source.substr(warnings.warnings().front().range.start.offset.value()),
              StartsWith(GetParam().marked));
}

INSTANTIATE_TEST_SUITE_P(
    Sources, XmlWarningTest,
    testing::Values(WarningCase{"HyphensInAComment", InSvg("<g/><!-- a -- b -->"), "<!-- a"},
                    WarningCase{"RepeatedAttribute", InSvg("<g id=\"a\" id=\"b\"/>"), "id=\"b\""},
                    WarningCase{"UndeclaredEntity", InSvg("<text>&none;</text>"), "&none;"}),
    [](const testing::TestParamInfo<WarningCase>& info) { return info.param.name; });

struct ErrorCase {
  std::string name;
  TextEdit edit;

  friend std::ostream& operator<<(std::ostream& os, const ErrorCase& param) {
    return os << param.name;
  }
};

class ErrorPlaceTest : public testing::TestWithParam<ErrorCase> {};

/// A part of the text that is read alone gives the same place as the whole text.
TEST_P(ErrorPlaceTest, IsTheOneInTheWholeText) {
  const std::string edited = ApplyToText(kSource, GetParam().edit);
  const auto whole = xml::XMLParser::Parse(edited, xml::XMLParser::Options::ParseAll());
  ASSERT_TRUE(whole.hasError());
  ASSERT_THAT(whole.error().range.start.offset, Ne(std::nullopt));

  SourceView view = OpenView(kSource);
  const SourceEditResult result = ApplyToPane(view, GetParam().edit, kWhileTyping);

  EXPECT_THAT(result, IsSyntaxDraft());
  ASSERT_THAT(result.diagnostic, Ne(std::nullopt));
  EXPECT_THAT(result.diagnostic->reason, Eq(whole.error().reason));
  EXPECT_THAT(result.diagnostic->range.start.offset, Eq(whole.error().range.start.offset));
}

INSTANTIATE_TEST_SUITE_P(Places, ErrorPlaceTest,
                         testing::Values(ErrorCase{"Prolog", {"<!-- start -->", "<b c=x/>"}},
                                         ErrorCase{"RootTag", {"<svg ", "<svg c=x "}},
                                         ErrorCase{"Content", {"width=\"5\"", "width=5"}},
                                         ErrorCase{"Epilog", {"<!-- end -->", "<b c=x/>"}}),
                         [](const testing::TestParamInfo<ErrorCase>& info) {
                           return info.param.name;
                         });

/// A change of the text in front of a draft with an error.
struct ChangeInFrontCase {
  std::string name;
  std::function<void(SourceView&)> change;

  friend std::ostream& operator<<(std::ostream& os, const ChangeInFrontCase& param) {
    return os << param.name;
  }
};

class DiagnosticOfADraftTest : public testing::TestWithParam<ChangeInFrontCase> {};

TEST_P(DiagnosticOfADraftTest, FollowsItsText) {
  const std::string broken = "width=5";
  SourceView view = OpenView(kSource);
  ASSERT_THAT(ApplyToPane(view, {"width=\"5\"", broken}, kWhileTyping), IsSyntaxDraft());
  const auto distance = [&view, &broken] {
    const std::optional<ParseDiagnostic> diagnostic = view.latestDiagnostic();
    return diagnostic.has_value() && diagnostic->range.start.offset.has_value()
               ? static_cast<std::ptrdiff_t>(*diagnostic->range.start.offset) -
                     static_cast<std::ptrdiff_t>(view.paneText().find(broken))
               : std::ptrdiff_t{-1};
  };
  const std::ptrdiff_t before = distance();
  ASSERT_THAT(before, testing::AllOf(testing::Ge(0), testing::Le(7)));
  const std::size_t sizeBefore = view.paneSize();

  GetParam().change(view);

  EXPECT_THAT(view.paneSize(), Ne(sizeBefore));
  EXPECT_THAT(distance(), Eq(before));
}

INSTANTIATE_TEST_SUITE_P(
    Changes, DiagnosticOfADraftTest,
    testing::Values(ChangeInFrontCase{"AcceptedTyping",
                                      [](SourceView& view) {
                                        EXPECT_THAT(
                                            ApplyToPane(view, {"<path/>", ""}, kWhileTyping),
                                            IsAccepted());
                                      }},
                    ChangeInFrontCase{"AnotherDraft",
                                      [](SourceView& view) {
                                        EXPECT_THAT(ApplyToPane(view, kBreakFirst, kWhileTyping),
                                                    IsSyntaxDraft());
                                      }},
                    ChangeInFrontCase{"Attribute",
                                      [](SourceView& view) {
                                        SVGElement circle =
                                            view.document().querySelector("#first").value();
                                        EXPECT_THAT(circle.setAttribute("r", "10"), Succeeds());
                                      }},
                    ChangeInFrontCase{"RemovedElement",
                                      [](SourceView& view) {
                                        view.document().querySelector("#g").value().remove();
                                      }},
                    ChangeInFrontCase{"EditOfTheAcceptedText",
                                      [](SourceView& view) {
                                        const std::size_t start = view.sourceText().find("first");
                                        EXPECT_THAT(
                                            view.applyAcceptedDocumentEdit(start, start + 5, "f"),
                                            IsAccepted());
                                      }}),
    [](const testing::TestParamInfo<ChangeInFrontCase>& info) { return info.param.name; });

}  // namespace
}  // namespace donner::svg::source
