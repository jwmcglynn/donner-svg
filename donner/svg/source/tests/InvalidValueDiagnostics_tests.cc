/// @file
/// An edit with a value that cannot be used is accepted, and it reports what is wrong and where.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>

#include "donner/base/FileOffset.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::Field;
using testing::HasSubstr;
using testing::Optional;

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

/// The part of \p source that \p range covers.
std::string TextAt(std::string_view source, const SourceRange& range) {
  const std::size_t start = std::min(range.start.offset.value_or(source.size()), source.size());
  const std::size_t end = std::min(range.end.offset.value_or(source.size()), source.size());
  return std::string(source.substr(start, std::max(start, end) - start));
}

/// Matches a diagnostic with a reason that contains \p reason.
auto HasReason(const std::string& reason) {
  return Optional(Field("reason", &ParseDiagnostic::reason, HasSubstr(reason)));
}

/// An edit that brings an invalid value into the source.
struct InvalidValueCase {
  std::string name;
  std::string content;
  TextEdit edit;
  std::string reason;
  std::string marked;  ///< Text that the diagnostic points to.

  friend std::ostream& operator<<(std::ostream& os, const InvalidValueCase& param) {
    return os << param.name;
  }
};

class InvalidValueTest : public testing::TestWithParam<InvalidValueCase> {};

TEST_P(InvalidValueTest, IsReportedUntilItIsRepaired) {
  const std::string source = InSvg(GetParam().content);
  const TextEdit& edit = GetParam().edit;
  SourceView view = OpenView(source);

  const SourceEditResult broken = ApplyToPane(view, edit);
  EXPECT_THAT(broken, IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(ApplyToText(source, edit)));
  EXPECT_THAT(view.hasDrafts(), Eq(false));
  EXPECT_THAT(broken.diagnostic, HasReason(GetParam().reason));
  if (broken.diagnostic) {
    EXPECT_THAT(TextAt(view.sourceText(), broken.diagnostic->range), Eq(GetParam().marked));
  }

  const SourceEditResult repaired = ApplyToPane(view, {edit.replacement, edit.needle});
  EXPECT_THAT(repaired, IsAccepted());
  EXPECT_THAT(repaired.diagnostic, Eq(std::nullopt));
  EXPECT_THAT(view.sourceText(), Eq(source));
}

INSTANTIATE_TEST_SUITE_P(
    Edits, InvalidValueTest,
    testing::Values(InvalidValueCase{"Length",
                                     "<g/><rect width=\"5\"/>",
                                     {"5", "not-a-length"},
                                     "Invalid length or percentage",
                                     "width=\"not-a-length\""},
                    InvalidValueCase{
                        "Paint", "<g/><rect fill=\"blue\"/>", {"blue", "blu"}, "", "fill=\"blu\""},
                    InvalidValueCase{"ViewBox",
                                     "<g/><pattern viewBox=\"0 0 1 2\"/>",
                                     {"1 2", "1 -2"},
                                     "Width and height should be positive",
                                     "viewBox=\"0 0 1 -2\""},
                    InvalidValueCase{"NewElement",
                                     "<g><rect id=\"a\" width=\"5\"/><rect id=\"b\"/></g>",
                                     {"<rect id=\"a\" width=\"5\"/><rect id=\"b\"/>",
                                      "<rect id=\"c\" width=\"not-a-length\"/>"},
                                     "Invalid length or percentage",
                                     "width=\"not-a-length\""},
                    InvalidValueCase{"NewElementInANewGroup",
                                     "<g/>",
                                     {"<g/>", "<g><rect width=\"not-a-length\"/></g>"},
                                     "Invalid length or percentage",
                                     "width=\"not-a-length\""}),
    [](const testing::TestParamInfo<InvalidValueCase>& info) { return info.param.name; });

/// \ref SVGDocument::setElementAttribute reports the same with and without a source view.
TEST(InvalidValueFromTheCanvas, SetElementAttributeReportsIt) {
  SourceView view = OpenView(InSvg("<rect width=\"1\"/>"));
  const SVGElement rect = Find(view.document(), "rect");

  const xml::ApplySourceEditResult result =
      view.document().setElementAttribute(rect, "width", "not-a-length");

  EXPECT_THAT(result.applied, Eq(true));
  EXPECT_THAT(result.diagnostic, HasReason("Invalid length or percentage"));
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<rect width=\"not-a-length\"/>")));

  const xml::ApplySourceEditResult repaired =
      view.document().setElementAttribute(rect, "width", "2");
  EXPECT_THAT(repaired.applied, Eq(true));
  EXPECT_THAT(repaired.diagnostic, Eq(std::nullopt));
}

TEST(InvalidValueFromTheCanvas, InsertElementReportsIt) {
  SourceView view = OpenView(InSvg("<g/>"));
  SVGElement rect = SVGElement::CreateElement(view.document(), "rect").value();
  EXPECT_THAT(rect.setAttribute("width", "not-a-length"), Succeeds());

  const xml::ApplySourceEditResult result =
      view.document().insertElement(Find(view.document(), "g"), rect);

  EXPECT_THAT(result.applied, Eq(true));
  EXPECT_THAT(result.diagnostic, HasReason("Invalid length or percentage"));
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<g><rect width=\"not-a-length\"/></g>")));
}

}  // namespace
}  // namespace donner::svg::source
