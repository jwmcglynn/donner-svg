/// @file
/// Edits of documents that are about as large as the limits of the parser allow.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>

#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::Not;

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

/// The first place where two texts differ. The texts are too long to print them.
std::optional<std::size_t> FirstDifference(std::string_view a, std::string_view b) {
  const auto [first, second] = std::mismatch(a.begin(), a.end(), b.begin(), b.end());
  if (first == a.end() && second == b.end()) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(first - a.begin());
}

/// A new `<g>` with \p depth elements in each other below it.
SVGElement NewNestedGroup(SVGDocument& document, int depth) {
  SVGElement group = SVGElement::CreateElement(document, "g").value();
  SVGElement parent = group;
  for (int i = 0; i < depth; ++i) {
    const SVGElement child = SVGElement::CreateElement(document, "g").value();
    EXPECT_THAT(parent.appendChild(child), Succeeds());
    parent = child;
  }
  return group;
}

/// `<e a0="" a1="" ...>` with \p count attributes.
std::string ElementWithAttributes(std::size_t count) {
  std::string element = "<e";
  for (std::size_t i = 0; i < count; ++i) {
    element += " a" + std::to_string(i) + "=\"\"";
  }
  return element + "/>";
}

/// The parser accepts at most this many attributes on an element.
constexpr std::size_t kMaximumElementAttributes = 1000;

/// The parser accepts at most this many attributes in a document.
constexpr std::size_t kMaximumTotalAttributes = 100'000;

/// A source with `<r id="r"/>` and one attribute less than one of the limits allows.
struct AttributeCase {
  std::string name;
  std::string (*source)();

  friend std::ostream& operator<<(std::ostream& os, const AttributeCase& param) {
    return os << param.name;
  }
};

std::string OneLessOnTheElement() {
  // The ID is an attribute as well.
  std::string element = ElementWithAttributes(kMaximumElementAttributes - 2);
  return InSvg("<r id=\"r\"" + element.substr(2));
}

std::string OneLessInTheDocument() {
  // The namespace of the root element and the ID are attributes as well.
  std::string content = "<r id=\"r\"/>";
  std::size_t remaining = kMaximumTotalAttributes - 3;
  while (remaining > 0) {
    const std::size_t count = std::min(remaining, kMaximumElementAttributes);
    content += ElementWithAttributes(count);
    remaining -= count;
  }
  return InSvg(content);
}

class AttributeLimitTest : public testing::TestWithParam<AttributeCase> {
protected:
  static constexpr std::string_view kOne = "id=\"r\" b=\"1\"";
  static constexpr std::string_view kTwo = "id=\"r\" b=\"1\" c=\"1\"";
};

TEST_P(AttributeLimitTest, OpensAtTheLimitOnly) {
  const std::string source = GetParam().source();
  EXPECT_THAT(OpenError(ApplyToText(source, {"id=\"r\"", std::string(kOne)})), Eq(std::nullopt));
  EXPECT_THAT(OpenError(ApplyToText(source, {"id=\"r\"", std::string(kTwo)})),
              Not(Eq(std::nullopt)));
}

TEST_P(AttributeLimitTest, AcceptsASourceEditAtTheLimit) {
  SourceView view = OpenView(GetParam().source());
  EXPECT_THAT(ApplyToPane(view, {"id=\"r\"", std::string(kOne)}), IsAccepted());
}

TEST_P(AttributeLimitTest, KeepsASourceEditOverTheLimitAsADraft) {
  const std::string source = GetParam().source();
  SourceView view = OpenView(source);
  EXPECT_THAT(ApplyToPane(view, {"id=\"r\"", std::string(kTwo)}), IsLimitDraft());
  EXPECT_THAT(FirstDifference(view.sourceText(), source), Eq(std::nullopt));
}

TEST_P(AttributeLimitTest, AcceptsEditsOneAfterAnother) {
  SourceView view = OpenView(GetParam().source());
  EXPECT_THAT(ApplyToPane(view, {"id=\"r\"", std::string(kOne)}), IsAccepted());
  EXPECT_THAT(ApplyToPane(view, {std::string(kOne), "id=\"r\" c=\"1\""}), IsAccepted());
  EXPECT_THAT(ApplyToPane(view, {"id=\"r\" c=\"1\"", "id=\"r\" c=\"1\" d=\"1\""}), IsLimitDraft());
}

TEST_P(AttributeLimitTest, AppliesACanvasEditAtTheLimitOnly) {
  SourceView view = OpenView(GetParam().source());
  SVGElement element = Find(view.document(), "#r");
  EXPECT_THAT(element.setAttribute("b", "1"), Succeeds());
  const std::string source(view.sourceText());
  EXPECT_THAT(element.setAttribute("c", "1"), Not(Succeeds()));
  EXPECT_THAT(element.getAttribute("c"), Eq(std::nullopt));
  EXPECT_THAT(FirstDifference(view.sourceText(), source), Eq(std::nullopt));
  EXPECT_THAT(element.setAttribute("b", "2"), Succeeds()) << "no new attribute";
}

INSTANTIATE_TEST_SUITE_P(Limits, AttributeLimitTest,
                         testing::Values(AttributeCase{"Element", &OneLessOnTheElement},
                                         AttributeCase{"Document", &OneLessInTheDocument}),
                         [](const testing::TestParamInfo<AttributeCase>& info) {
                           return info.param.name;
                         });

TEST(RaisedLimits, AllowMoreDepthThanTheDefault) {
  SourceView::Options options;
  options.parseOptions.maximumTreeDepth = 300;
  SourceView view = OpenView(InSvg("<g id=\"g\"/>"), options);
  std::string opening;
  std::string closing;
  for (int i = 0; i < 270; ++i) {
    opening += "<g>";
    closing += "</g>";
  }
  EXPECT_THAT(ApplyToPane(view, {"<g id=\"g\"/>", opening + "<g id=\"g\"/>" + closing}),
              IsAccepted());
  EXPECT_THAT(Find(view.document(), "#g").appendChild(NewNestedGroup(view.document(), 2)),
              Succeeds());
}

}  // namespace
}  // namespace donner::svg::source
