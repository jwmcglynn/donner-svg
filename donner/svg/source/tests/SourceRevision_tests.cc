/// @file
/// How often a change of the text raises the revision of the document.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>

#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGTextElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

struct RevisionCase {
  std::string name;
  void (*change)(SourceView& view);
  std::uint64_t raises = 0;  ///< How often the revision grows.
  std::string text;          ///< Text of `#e` afterwards.

  friend std::ostream& operator<<(std::ostream& os, const RevisionCase& param) {
    return os << param.name;
  }
};

using RevisionParam = std::tuple<RevisionCase, bool>;

/// The second parameter tells whether the element was changed by an edit before.
class SourceRevisionTest : public testing::TestWithParam<RevisionParam> {};

TEST_P(SourceRevisionTest, GrowsOnceForAChange) {
  const auto& [param, editedBefore] = GetParam();
  SourceView view = OpenView(InSvg("<text id=\"e\">old</text><g id=\"to\"/>"));
  if (editedBefore) {
    EXPECT_THAT(ApplyToPane(view, {"</text>", "</text><g/>"}), IsAccepted());
  }
  const std::uint64_t before = view.document().handle()->revision();

  param.change(view);

  EXPECT_THAT(view.document().handle()->revision() - before, Eq(param.raises));
  EXPECT_THAT(Find(view.document(), "#e").textContent(), Eq(param.text));
}

void Accept(SourceView& view, const TextEdit& edit) {
  EXPECT_THAT(ApplyToPane(view, edit), IsAccepted());
}

INSTANTIATE_TEST_SUITE_P(
    Changes, SourceRevisionTest,
    testing::Combine(
        testing::Values(
            RevisionCase{"TextInSource", [](SourceView& view) { Accept(view, {"old", "new"}); }, 1,
                         "new"},
            RevisionCase{"TextRemovedInSource", [](SourceView& view) { Accept(view, {"old", ""}); },
                         1, ""},
            RevisionCase{"AttributeInSource",
                         [](SourceView& view) { Accept(view, {"id=\"to\"", "id=\"to\" x=\"1\""}); },
                         1, "old"},
            RevisionCase{"ElementInSource",
                         [](SourceView& view) { Accept(view, {"<g id=\"to\"/>", "<path/>"}); }, 1,
                         "old"},
            RevisionCase{"SameTextInSource", [](SourceView& view) { Accept(view, {"old", "old"}); },
                         0, "old"},
            RevisionCase{"SpaceInTagInSource",
                         [](SourceView& view) { Accept(view, {"\"to\"/", "\"to\" /"}); }, 0, "old"},
            RevisionCase{"BrokenSource",
                         [](SourceView& view) {
                           EXPECT_THAT(ApplyToPane(view, {"old", "one<tspan"}), IsSyntaxDraft());
                         },
                         0, "old"},
            RevisionCase{"TextOfElement",
                         [](SourceView& view) {
                           EXPECT_THAT(Find(view.document(), "#e").setTextContent("new"),
                                       Succeeds());
                         },
                         1, "new"},
            RevisionCase{"AttributeOfElement",
                         [](SourceView& view) {
                           EXPECT_THAT(Find(view.document(), "#to").setAttribute("x", "1"),
                                       Succeeds());
                         },
                         1, "old"},
            RevisionCase{
                "AbsentAttributeRemoved",
                [](SourceView& view) { Find(view.document(), "#to").removeAttribute("fill"); }, 0,
                "old"},
            RevisionCase{"NoTextInEmptyElement",
                         [](SourceView& view) {
                           EXPECT_THAT(Find(view.document(), "#to").setTextContent(""), Succeeds());
                         },
                         0, "old"},
            RevisionCase{"LastChildAppendedAgain",
                         [](SourceView& view) {
                           SVGDocument& document = view.document();
                           EXPECT_THAT(document.svgElement().appendChild(Find(document, "#to")),
                                       Succeeds());
                         },
                         0, "old"},
            RevisionCase{"InsertedBeforeItsNextSibling",
                         [](SourceView& view) {
                           SVGDocument& document = view.document();
                           const SVGElement element = Find(document, "#e");
                           EXPECT_THAT(
                               document.svgElement().insertBefore(element, element.nextSibling()),
                               Succeeds());
                         },
                         0, "old"},
            RevisionCase{"InsertedBeforeItself",
                         [](SourceView& view) {
                           SVGDocument& document = view.document();
                           const SVGElement element = Find(document, "#e");
                           EXPECT_THAT(document.svgElement().insertBefore(element, element),
                                       Succeeds());
                         },
                         0, "old"}),
        testing::Bool()),
    [](const testing::TestParamInfo<RevisionParam>& info) {
      return std::get<0>(info.param).name + (std::get<1>(info.param) ? "_EditedBefore" : "_Opened");
    });

/// Text that was appended to the element stays when the source is replaced by the same text.
TEST(SourceRevision, SameSourceKeepsAppendedText) {
  SourceView view = OpenView(InSvg("<text id=\"e\">old</text>"));
  Find(view.document(), "#e").cast<SVGTextElement>().appendText("!");
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<text id=\"e\">old!</text>")));
  const std::uint64_t revision = view.document().handle()->revision();

  Accept(view, {"old!", "old!"});

  EXPECT_THAT(view.document().handle()->revision(), Eq(revision));
  EXPECT_THAT(Find(view.document(), "#e").textContent(), Eq("old!"));
}

}  // namespace
}  // namespace donner::svg::source
