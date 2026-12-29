/// @file
/// Attribute changes that are planned without changing the document.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/base/xml/XMLQualifiedName.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using namespace std::string_view_literals;

using testing::Eq;
using testing::IsEmpty;
using testing::Ne;
using testing::SizeIs;

/// Content in front of the changed element: a comment and an element that looks almost the same.
constexpr std::string_view kBefore = "<!-- note --><rect width=\"1\"/>";

/// A change of an attribute of the last element, which has no id.
struct PlanCase {
  std::string name;
  std::string tag;                        ///< Text of the element.
  xml::XMLQualifiedNameRef attribute;     ///< Attribute to change.
  std::optional<std::string_view> value;  ///< New value, or `std::nullopt` to remove it.
  std::string expected;                   ///< Text of the element afterwards.

  friend std::ostream& operator<<(std::ostream& os, const PlanCase& param) {
    return os << param.name;
  }
};

std::string CaseName(const testing::TestParamInfo<PlanCase>& info) {
  return info.param.name;
}

/// The document around \p tag.
std::string DocumentWith(std::string_view tag) {
  return R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:svg="http://www.w3.org/2000/svg" )"
         R"(xmlns:xlink="http://www.w3.org/1999/xlink">)" +
         std::string(kBefore) + std::string(tag) + "</svg>";
}

std::string Apply(std::string text, const SourceByteDelta& delta) {
  EXPECT_THAT(text.substr(delta.start, delta.oldLength), Eq(delta.oldText));
  return text.replace(delta.start, delta.oldLength, delta.newText);
}

class AttributePlanTest : public testing::TestWithParam<PlanCase> {};

/// The plan changes nothing, and it is the change that the document makes afterwards.
TEST_P(AttributePlanTest, IsWhatTheChangeWrites) {
  const PlanCase& param = GetParam();
  SourceView view = OpenView(DocumentWith(param.tag));
  SVGElement element = view.document().svgElement().lastChild().value();
  const ViewState before = StateOf(view);

  const std::optional<SourceByteDelta> plan =
      view.planAttributeChange(element, param.attribute, param.value);

  EXPECT_THAT(StateOf(view), Eq(before));
  ASSERT_THAT(plan, Ne(std::nullopt));
  EXPECT_THAT(Apply(before.sourceText, *plan), Eq(DocumentWith(param.expected)));

  (void)view.takePendingByteDeltas();
  if (param.value) {
    EXPECT_THAT(element.setAttribute(param.attribute, *param.value), Succeeds());
  } else {
    element.removeAttribute(param.attribute);
  }
  EXPECT_THAT(view.sourceText(), Eq(DocumentWith(param.expected)));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());

  const std::vector<SourceByteDelta> written = view.takePendingByteDeltas();
  ASSERT_THAT(written, SizeIs(1));
  EXPECT_THAT(Apply(before.sourceText, written.front()), Eq(DocumentWith(param.expected)));
}

INSTANTIATE_TEST_SUITE_P(Values, AttributePlanTest,
                         testing::Values(PlanCase{"Replace", R"(<rect x="1" fill="red" y="2"/>)",
                                                  "fill", "blue",
                                                  R"(<rect x="1" fill="blue" y="2"/>)"},
                                         PlanCase{"ReplaceInSingleQuotes", "<rect fill='red'/>",
                                                  "fill", "blue", "<rect fill='blue'/>"},
                                         PlanCase{"ReplaceWithEmpty", R"(<rect class="a"/>)",
                                                  "class", "", R"(<rect class=""/>)"},
                                         PlanCase{"IsEscaped", R"(<rect class="a"/>)", "class",
                                                  "a<b&c", R"(<rect class="a&lt;b&amp;c"/>)"},
                                         PlanCase{"PrefixedAttribute", R"(<use xlink:href="#a"/>)",
                                                  xml::XMLQualifiedNameRef("xlink", "href"), "#b",
                                                  R"(<use xlink:href="#b"/>)"}),
                         CaseName);

/// The value of the last one counts, as for the parser.
INSTANTIATE_TEST_SUITE_P(
    WrittenTwice, AttributePlanTest,
    testing::Values(
        PlanCase{"Replace", R"(<rect x="1" x="2"/>)", "x", "9", R"(<rect x="1" x="9"/>)"},
        PlanCase{"ReplaceAmongOthers", R"(<rect x="1" y="3" x='2' fill="red"/>)", "x", "9",
                 R"(<rect x="1" y="3" x='9' fill="red"/>)"},
        PlanCase{"Remove", R"(<rect x="1" x="2"/>)", "x", std::nullopt, "<rect/>"},
        PlanCase{"RemoveAmongOthers", R"(<rect x="1" y="3" x="2" fill="red" x="4" width="5"/>)",
                 "x", std::nullopt, R"(<rect y="3" fill="red" width="5"/>)"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    Insertions, AttributePlanTest,
    testing::Values(
        PlanCase{"IntoEmptyTag", "<rect/>", "fill", "blue", R"(<rect fill="blue"/>)"},
        PlanCase{"BeforeSpaceAtTheEnd", R"(<rect x="1" />)", "fill", "blue",
                 R"(<rect x="1" fill="blue"/>)"},
        PlanCase{"IntoTagWithContent", "<g></g>", "fill", "blue", R"(<g fill="blue"></g>)"},
        PlanCase{"BehindTab", "<rect\tx=\"1\"/>", "fill", "blue", "<rect\tx=\"1\" fill=\"blue\"/>"},
        PlanCase{"BehindLineBreak", "<rect\nx=\"1\"/>", "fill", "blue",
                 "<rect\nx=\"1\" fill=\"blue\"/>"},
        PlanCase{"BehindCarriageReturn", "<rect\rx=\"1\"/>", "fill", "blue",
                 "<rect\rx=\"1\" fill=\"blue\"/>"},
        PlanCase{"PrefixedTag", R"(<svg:rect svg:id="a"/>)", "fill", "blue",
                 R"(<svg:rect svg:id="a" fill="blue"/>)"},
        PlanCase{"PrefixedNextToTheSameName", R"(<use href="#a"/>)",
                 xml::XMLQualifiedNameRef("xlink", "href"), "#b",
                 R"(<use href="#a" xlink:href="#b"/>)"},
        PlanCase{"BehindTagEndInDoubleQuotes", R"(<rect class="a > b / c"/>)", "fill", "blue",
                 R"(<rect class="a > b / c" fill="blue"/>)"},
        PlanCase{"BehindTagEndInSingleQuotes", "<rect class='a > b / c'/>", "fill", "blue",
                 "<rect class='a > b / c' fill=\"blue\"/>"}),
    CaseName);

INSTANTIATE_TEST_SUITE_P(
    Removals, AttributePlanTest,
    testing::Values(PlanCase{"Only", R"(<rect fill="red"/>)", "fill", std::nullopt, "<rect/>"},
                    PlanCase{"Middle", R"(<rect x="1" fill="red" y="2"/>)", "fill", std::nullopt,
                             R"(<rect x="1" y="2"/>)"},
                    PlanCase{"Last", R"(<rect x="1" fill="red"/>)", "fill", std::nullopt,
                             R"(<rect x="1"/>)"},
                    PlanCase{"BehindTab", "<rect x=\"1\"\tfill=\"red\" y=\"2\"/>", "fill",
                             std::nullopt, R"(<rect x="1" y="2"/>)"},
                    PlanCase{"BehindLineBreak", "<rect x=\"1\"\nfill=\"red\" y=\"2\"/>", "fill",
                             std::nullopt, R"(<rect x="1" y="2"/>)"},
                    PlanCase{"BehindCarriageReturn", "<rect x=\"1\"\rfill=\"red\" y=\"2\"/>",
                             "fill", std::nullopt, R"(<rect x="1" y="2"/>)"}),
    CaseName);

TEST(AttributePlans, RemovalOfAMissingAttributeHasNoPlan) {
  SourceView view = OpenView(DocumentWith("<rect/>"));
  const SVGElement element = view.document().svgElement().lastChild().value();
  EXPECT_THAT(view.planAttributeChange(element, "fill", std::nullopt), Eq(std::nullopt));
}

TEST(AttributePlans, ForbiddenCharacterHasNoPlan) {
  SourceView view = OpenView(DocumentWith(R"(<rect fill="red"/>)"));
  const SVGElement element = view.document().svgElement().lastChild().value();
  EXPECT_THAT(view.planAttributeChange(element, "fill", "a\0b"sv), Eq(std::nullopt));
  EXPECT_THAT(view.planAttributeChange(element, "stroke", "a\0b"sv), Eq(std::nullopt));
}

/// The canvas refuses the same names.
TEST(AttributePlans, InvalidNameHasNoPlan) {
  SourceView view = OpenView(DocumentWith("<rect/>"));
  SVGElement element = view.document().svgElement().lastChild().value();
  for (const std::string_view name : {"", "a b", "a=b", "1a", "-a", "a;b", "a\x80"}) {
    SCOPED_TRACE(name);
    EXPECT_THAT(view.planAttributeChange(element, name, "blue"), Eq(std::nullopt));
    EXPECT_FALSE(element.setAttribute(name, "blue").has_value());
  }
}

TEST(AttributePlans, ElementOutsideTheSourceHasNoPlan) {
  SourceView view = OpenView(DocumentWith("<rect/>"));
  const SVGElement created = SVGElement::CreateElement(view.document(), "rect").value();
  EXPECT_THAT(view.planAttributeChange(created, "fill", "blue"), Eq(std::nullopt));
  SVGElement removed = view.document().svgElement().lastChild().value();
  removed.remove();
  EXPECT_THAT(view.planAttributeChange(removed, "fill", "blue"), Eq(std::nullopt));
}

/// A plan for the bytes of one tag starts at the place of the tag in the file.
TEST(AttributePlans, PlanForATagStartsAtItsPlace) {
  constexpr std::string_view kTag = R"(<rect fill="red"/>)";
  const std::string file = std::string(kBefore) + std::string(kTag);
  const std::optional<SourceByteDelta> plan =
      SourceView::PlanOpeningTagAttributeChange(kTag, kBefore.size(), "fill", "blue");
  ASSERT_THAT(plan, Ne(std::nullopt));
  EXPECT_THAT(Apply(file, *plan), Eq(std::string(kBefore) + R"(<rect fill="blue"/>)"));
}

/// A tag that is not complete.
struct BrokenTagCase {
  std::string name;
  std::string_view tag;

  friend std::ostream& operator<<(std::ostream& os, const BrokenTagCase& param) {
    return os << param.name;
  }
};

class BrokenTagTest : public testing::TestWithParam<BrokenTagCase> {};

TEST_P(BrokenTagTest, HasNoPlan) {
  EXPECT_THAT(SourceView::PlanOpeningTagAttributeChange(GetParam().tag, 0, "fill", "blue"),
              Eq(std::nullopt));
  EXPECT_THAT(SourceView::PlanOpeningTagAttributeChange(GetParam().tag, 0, "fill", std::nullopt),
              Eq(std::nullopt));
}

INSTANTIATE_TEST_SUITE_P(Tags, BrokenTagTest,
                         testing::Values(BrokenTagCase{"Empty", ""},
                                         BrokenTagCase{"OnlyTheName", "<rect"},
                                         BrokenTagCase{"NoEnd", "<rect x=\"1\" "},
                                         BrokenTagCase{"OpenQuote", "<rect x=\"1\" class=\"open"},
                                         BrokenTagCase{"NoTagStart", "words"}),
                         [](const testing::TestParamInfo<BrokenTagCase>& info) {
                           return info.param.name;
                         });

}  // namespace
}  // namespace donner::svg::source
