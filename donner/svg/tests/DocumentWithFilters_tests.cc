/// @file
/// A document with filters can be read, edited and saved in every build. A build without filters
/// draws its elements unfiltered and warns about it.
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/tests/BaseTestUtils.h"
#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/tests/ParseResultTestUtils.h"
#include "donner/editor/tests/BitmapGoldenCompare.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGUnknownElement.h"
#include "donner/svg/SVGWriter.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/renderer/Renderer.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/tests/ParserTestUtils.h"

namespace donner::svg {
namespace {

using testing::ElementsAre;
using testing::HasSubstr;
using testing::IsEmpty;
using testing::Ne;
using testing::Optional;

/// The start tag and the background of a 16x16 document.
constexpr std::string_view kStart =
    R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" )"
    R"(width="16" height="16"><rect width="16" height="16" fill="white"/>)";

/// Two filters, one of which refers to the other. The attributes are in the order in which the
/// writer puts them.
constexpr std::string_view kFilters =
    R"(<defs><filter filterUnits="userSpaceOnUse" height="16" id="base" width="16" x="0" y="0">)"
    R"(<feFlood flood-color="red" flood-opacity="0.5" id="flood" result="red"/>)"
    R"(<feMerge id="merge"><feMergeNode in="red"/><feMergeNode in="SourceGraphic"/></feMerge>)"
    R"(</filter><filter xlink:href="#base" id="f" primitiveUnits="bogus"/></defs>)";

/// An element that uses the filters, and the end of the document.
constexpr std::string_view kFilteredRect =
    R"svg(<rect fill="blue" filter="url(#f)" height="8" id="r" width="8" x="4" y="4"/></svg>)svg";

std::string Source() {
  return std::string(kStart) + std::string(kFilters) + std::string(kFilteredRect);
}

SVGDocument Parse(std::string_view source, const parser::SVGParser::Options& options = {}) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto document = parser::SVGParser::ParseSVG(source, warnings, options);
  EXPECT_THAT(document, NoParseError());
  return std::move(document).result();
}

source::SourceView OpenView(std::string_view source) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  auto view = source::SourceView::Open(source, warnings);
  EXPECT_FALSE(view.hasError()) << view.error();
  return std::move(view).result();
}

SVGElement Find(SVGDocument& document, std::string_view selector) {
  auto element = document.querySelector(selector);
  EXPECT_THAT(element, Ne(std::nullopt)) << selector;
  return element.value();
}

std::string Written(const SVGDocument& document) {
  auto text = WriteSvg(document);
  EXPECT_THAT(text, HoldsValue(testing::_));
  return text.has_value() ? text.value() : std::string();
}

RendererBitmap Draw(SVGDocument& document, ParseWarningSink& warnings) {
  Renderer renderer;
  renderer.draw(document, warnings);
  return renderer.takeSnapshot();
}

auto IsOmittedFilterWarning() {
  return testing::Field(&ParseDiagnostic::reason,
                        testing::Eq(RcString("The document uses filters, which this build does not "
                                             "include. Elements are drawn without them")));
}

TEST(DocumentWithFilters, ElementsKeepTheirTreeAndAttributes) {
  SVGDocument document = Parse(Source());

  const SVGElement filter = Find(document, "#base");
  EXPECT_EQ(filter.type(), TypeInThisBuild(ElementType::Filter));
  EXPECT_EQ(filter.tryCast<SVGUnknownElement>().has_value(), !BuildHasFilters());
  EXPECT_EQ(filter.tagName(), xml::XMLQualifiedNameRef("filter"));
  EXPECT_THAT(filter.getAttribute("filterUnits"), Optional(RcString("userSpaceOnUse")));

  const SVGElement flood = Find(document, "filter > feFlood[result='red']");
  EXPECT_EQ(flood.type(), TypeInThisBuild(ElementType::FeFlood));
  EXPECT_EQ(flood, Find(document, "#flood"));
  EXPECT_EQ(flood.parentElement(), filter);
  EXPECT_EQ(flood.nextSibling(), Find(document, "#merge"));
  EXPECT_THAT(flood.getAttribute("flood-color"), Optional(RcString("red")));

  EXPECT_THAT(Find(document, "#f").getAttribute(xml::XMLQualifiedNameRef("xlink", "href")),
              Optional(RcString("#base")));
  EXPECT_THAT(Find(document, "#r").getAttribute("filter"), Optional(RcString("url(#f)")));
}

TEST(DocumentWithFilters, SavingKeepsTheFilters) {
  const SVGDocument document = Parse(Source());
  const std::string written = Written(document);
  EXPECT_THAT(written, HasSubstr(kFilters));
  EXPECT_THAT(written, HasSubstr(kFilteredRect));
  EXPECT_EQ(Written(Parse(written)), written);
}

/// Without user attributes the parser drops names that an element does not have. A filter element
/// that is not in the build knows no names, so all of its attributes stay.
TEST(DocumentWithFilters, SavingKeepsTheFiltersWithoutUserAttributes) {
  parser::SVGParser::Options options;
  options.disableUserAttributes = true;
  EXPECT_THAT(
      Written(Parse(Source(), options)),
      HasSubstr(R"(<feFlood flood-color="red" flood-opacity="0.5" id="flood" result="red"/>)"));
}

TEST(DocumentWithFilters, EditsReachTheSavedDocument) {
  SVGDocument document = Parse(Source());
  Find(document, "#base").setAttribute("width", "50%");
  Find(document, "#base").removeAttribute("height");
  Find(document, "#flood").setAttribute("flood-color", "lime");
  Find(document, "#merge").remove();

  auto created = SVGElement::CreateElement(document, "feOffset");
  ASSERT_THAT(created, HoldsValue(testing::_));
  const SVGElement offset = created.value();
  EXPECT_EQ(offset.type(), TypeInThisBuild(ElementType::FeOffset));
  EXPECT_EQ(offset.tagName(), xml::XMLQualifiedNameRef("feOffset"));
  Find(document, "#base").appendChild(offset);
  Find(document, "feOffset").setAttribute("dx", "3");

  EXPECT_THAT(
      Written(document),
      HasSubstr(R"(<filter filterUnits="userSpaceOnUse" id="base" width="50%" x="0" y="0">)"
                R"(<feFlood flood-color="lime" flood-opacity="0.5" id="flood" result="red"/>)"
                R"(<feOffset dx="3"/></filter>)"));
}

TEST(DocumentWithFilters, EditsOfTheDocumentReachTheSource) {
  source::SourceView view = OpenView(Source());
  EXPECT_EQ(view.sourceText(), Source());
  const SVGElement flood = Find(view.document(), "#flood");
  const auto result = view.document().setElementAttribute(flood, "result", "green");
  EXPECT_TRUE(result.applied);
  EXPECT_THAT(flood.getAttribute("result"), Optional(RcString("green")));
  EXPECT_THAT(std::string(view.sourceText()), HasSubstr(R"(id="flood" result="green"/>)"));
}

TEST(DocumentWithFilters, SourceEditsReachTheElements) {
  source::SourceView view = OpenView(Source());
  const SVGElement flood = Find(view.document(), "#flood");
  constexpr std::string_view kResult = R"(result="red")";
  const std::size_t start = view.sourceText().find(kResult);
  ASSERT_NE(start, std::string_view::npos);
  const source::SourceEditResult result = view.applyEdit(source::SourceEdit{
      .start = start, .end = start + kResult.size(), .replacement = R"(result="green")"});
  EXPECT_TRUE(result.accepted);
  EXPECT_EQ(Find(view.document(), "#flood"), flood);
  EXPECT_THAT(flood.getAttribute("result"), Optional(RcString("green")));
}

TEST(DocumentWithFilters, ClonesKeepTheFilters) {
  SVGDocument document = Parse(Source());
  const SVGElement filter = Find(document, "#base");
  const SVGElement copy = filter.cloneNode(/*deep=*/true);
  EXPECT_EQ(copy.type(), filter.type());

  const auto original = WriteSvg(filter);
  const auto copied = WriteSvg(copy);
  ASSERT_THAT(original, HoldsValue(HasSubstr("<feMergeNode in=\"red\"/>")));
  ASSERT_THAT(copied, HoldsValue(testing::_));
  EXPECT_EQ(copied.value(), original.value());
}

TEST(DocumentWithFilters, BuildWithoutFiltersDrawsUnfilteredAndWarnsOnce) {
  if (BuildHasFilters()) {
    GTEST_SKIP() << "This build has filters";
  }
  SVGDocument document = Parse(Source());
  SVGDocument unfiltered =
      Parse(std::string(kStart) + R"(<rect x="4" y="4" width="8" height="8" fill="blue"/></svg>)");

  // A sink that keeps nothing does not use up the warning.
  ParseWarningSink disabled = ParseWarningSink::Disabled();
  (void)Draw(document, disabled);

  ParseWarningSink warnings;
  ParseWarningSink unfilteredWarnings;
  editor::tests::CompareBitmapToBitmap(
      Draw(document, warnings), Draw(unfiltered, unfilteredWarnings), "document_without_filters",
      editor::tests::PixelmatchIdentityParams());
  EXPECT_THAT(warnings.warnings(), ElementsAre(IsOmittedFilterWarning()));
  EXPECT_THAT(unfilteredWarnings.warnings(), IsEmpty());

  Find(document, "#r").setAttribute("x", "5");
  ParseWarningSink later;
  (void)Draw(document, later);
  EXPECT_THAT(later.warnings(), IsEmpty());
}

/// Filter functions need no `<filter>` element, but they are left out too.
TEST(DocumentWithFilters, BuildWithoutFiltersWarnsAboutFilterFunctions) {
  if (BuildHasFilters()) {
    GTEST_SKIP() << "This build has filters";
  }
  SVGDocument document =
      Parse(std::string(kStart) +
            R"svg(<rect width="8" height="8" style="filter: blur(2px)"/></svg>)svg");
  ParseWarningSink warnings;
  (void)Draw(document, warnings);
  EXPECT_THAT(warnings.warnings(), ElementsAre(IsOmittedFilterWarning()));
}

TEST(DocumentWithFilters, BuildWithFiltersDoesNotWarn) {
  DONNER_SKIP_UNLESS_FILTERS_BUILT_IN();
  SVGDocument document = Parse(Source());
  ParseWarningSink warnings;
  (void)Draw(document, warnings);
  EXPECT_THAT(warnings.warnings(), IsEmpty());
}

}  // namespace
}  // namespace donner::svg
