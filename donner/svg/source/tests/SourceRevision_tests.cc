/// @file
/// How often a change of the text raises the revision of the document.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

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
            RevisionCase{"SpaceInRootTagInSource",
                         [](SourceView& view) { Accept(view, {"<svg ", "<svg  "}); }, 0, "old"},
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

/// The parameter tells whether there is a draft elsewhere.
class ReplacedElementsTest : public testing::TestWithParam<bool> {};

/// All replacements of a call are one change.
TEST_P(ReplacedElementsTest, GrowsTheRevisionOnce) {
  SourceView view =
      OpenView(InSvg("<text>ab</text><g id=\"g\"><rect id=\"r\"/><path id=\"p\"/></g>"));
  if (GetParam()) {
    EXPECT_THAT(ApplyToPane(view, {"ab", "a<b"}), IsSyntaxDraft());
  }
  SVGDocument& document = view.document();
  const SVGElement group = Find(document, "#g");
  SVGElement circle = SVGElement::CreateElement(document, "circle").value();
  EXPECT_THAT(circle.setAttribute("r", "5"), Succeeds());
  SVGElement text = SVGElement::CreateElement(document, "text").value();
  EXPECT_THAT(text.setTextContent("new"), Succeeds());
  const std::vector<SourceView::ElementReplacement> replacements{
      {.parent = group, .original = Find(document, "#r"), .replacement = circle},
      {.parent = group, .original = Find(document, "#p"), .replacement = text}};
  const std::uint64_t before = document.handle()->revision();
  const std::uint64_t version = view.sourceVersion();

  EXPECT_THAT(view.replaceElements(replacements), Succeeds());

  EXPECT_THAT(document.handle()->revision() - before, Eq(1u));
  EXPECT_THAT(view.sourceVersion() - version, Eq(1u));
  EXPECT_THAT(view.sourceText(),
              Eq(InSvg("<text>ab</text><g id=\"g\"><circle r=\"5\"/><text>new</text></g>")));
}

INSTANTIATE_TEST_SUITE_P(Drafts, ReplacedElementsTest, testing::Bool(),
                         [](const testing::TestParamInfo<bool>& info) {
                           return info.param ? "WithDraft" : "WithoutDraft";
                         });

/// An edit after which the whole text is read again, while there was a draft elsewhere.
struct FullReadCase {
  std::string name;
  void (*prepare)(SourceView& view);
  TextEdit edit;

  friend std::ostream& operator<<(std::ostream& os, const FullReadCase& param) {
    return os << param.name;
  }
};

class FullReadNextToADraftTest : public testing::TestWithParam<FullReadCase> {};

/// The document stays the same, and all drafts together are one change.
TEST_P(FullReadNextToADraftTest, GrowsTheRevisionOnce) {
  SourceView view = OpenView(InSvg("<g>one<rect/>two</g><text>ab</text>"));
  Accept(view, {"ab", "cd"});
  Accept(view, {"cd", "ef"});
  GetParam().prepare(view);
  ASSERT_TRUE(view.hasDrafts());
  const SVGElement text = Find(view.document(), "text");
  const std::uint64_t before = view.document().handle()->revision();

  Accept(view, GetParam().edit);

  EXPECT_THAT(view.sourceText(), testing::StartsWith("<!DOCTYPE svg>"));
  EXPECT_THAT(view.document().handle()->revision() - before, Eq(1u));
  EXPECT_THAT(Find(view.document(), "text"), IsElement(text));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, before), testing::IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Drafts, FullReadNextToADraftTest,
    testing::Values(FullReadCase{"DraftThatParsesByNow",
                                 [](SourceView& view) {
                                   EXPECT_THAT(ApplyToPane(view, {"one", "one<!--"}),
                                               IsSyntaxDraft());
                                   const std::size_t end = view.paneText().find("two") + 3;
                                   EXPECT_THAT(view.applyEdit(SourceEdit{.start = end,
                                                                         .end = end,
                                                                         .replacement = "-->",
                                                                         .deferDraftRetry = true}),
                                               IsAccepted());
                                 },
                                 {"<svg ", "<!DOCTYPE svg><svg "}},
                    FullReadCase{"DoctypeWaitsForTheRepair",
                                 [](SourceView& view) {
                                   EXPECT_THAT(ApplyToPane(view, {"two", "t<wo"}), IsSyntaxDraft());
                                   EXPECT_THAT(ApplyToPane(view, {"<svg ", "<!DOCTYPE svg><svg "}),
                                               IsSyntaxDraft());
                                 },
                                 {"t<wo", "two"}}),
    [](const testing::TestParamInfo<FullReadCase>& info) { return info.param.name; });

}  // namespace
}  // namespace donner::svg::source
