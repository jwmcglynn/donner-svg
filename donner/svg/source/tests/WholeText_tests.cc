/// @file
/// Edits that no part of the text can explain alone, so the whole text is read. The document and
/// all elements that are still in the text stay the same objects.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/xml/components/TreeComponent.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/properties/PropertyRegistry.h"
#include "donner/svg/renderer/RenderingContext.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;
using testing::Ne;
using testing::Optional;

SVGElement Find(SourceView& view, std::string_view selector) {
  return view.document().querySelector(selector).value();
}

/// Build what drawing needs.
void PrepareDrawing(SVGDocument& document) {
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  components::RenderingContext(document.registry()).instantiateRenderTree(false, warnings);
}

/// An edit, and whether the text is valid after it.
struct Step {
  TextEdit edit;
  bool valid = true;
};

struct WholeTextCase {
  std::string name;
  std::string source;
  std::vector<Step> steps;

  friend std::ostream& operator<<(std::ostream& os, const WholeTextCase& param) {
    return os << param.name;
  }
};

class WholeTextTest : public testing::TestWithParam<WholeTextCase> {
protected:
  /// Apply all steps and then take them back, and call \p check after each edit that is accepted.
  template <typename Check>
  static void EditAndUndo(SourceView& view, const Check& check) {
    std::vector<std::string> texts{view.paneText()};
    for (const Step& step : GetParam().steps) {
      SCOPED_TRACE(step.edit.needle + " -> " + step.edit.replacement);
      const std::uint64_t revision = view.document().handle()->revision();
      const SourceEditResult result = ApplyToPane(view, step.edit);
      if (step.valid) {
        EXPECT_THAT(result, IsAccepted());
        check(revision);
      } else {
        EXPECT_THAT(result, IsSyntaxDraft());
      }
      texts.push_back(view.paneText());
    }
    texts.pop_back();
    while (!texts.empty()) {
      SCOPED_TRACE("Undo to " + texts.back());
      const std::uint64_t revision = view.document().handle()->revision();
      (void)view.applyEdit(
          SourceEdit{.start = 0, .end = view.paneText().size(), .replacement = texts.back()});
      EXPECT_THAT(view.paneText(), Eq(texts.back()));
      if (view.hasCleanSourceProjection()) {
        check(revision);
      }
      texts.pop_back();
    }
    EXPECT_THAT(view.sourceText(), Eq(GetParam().source));
  }
};

TEST_P(WholeTextTest, KeepsTheDocumentAndItsElements) {
  SourceView view = OpenView(GetParam().source);
  PrepareDrawing(view.document());
  const DocumentState* const state = view.document().handle().get();
  const SVGElement root = view.document().svgElement();
  const std::optional<SVGElement> keep = view.document().querySelector("#keep");

  EditAndUndo(view, [&](std::uint64_t) {
    EXPECT_THAT(view.document().handle().get(), Eq(state));
    EXPECT_THAT(view.document().svgElement(), IsElement(root));
    if (keep.has_value()) {
      EXPECT_THAT(view.document().querySelector("#keep"), Optional(IsElement(*keep)));
    }
  });
}

TEST_P(WholeTextTest, IsTheSameAsAFreshParse) {
  SourceView view = OpenView(GetParam().source);
  PrepareDrawing(view.document());
  EditAndUndo(view, [&](std::uint64_t revision) {
    EXPECT_THAT(DifferencesAfterSourceEdits(view, revision), IsEmpty());
  });
}

const std::string kEntitySource =
    "<!DOCTYPE svg [<!ENTITY paint \"red\"><!ENTITY word \"Hi\">]>" +
    InSvg(
        "<style>rect { opacity: 0.5 }</style><g fill=\"&paint;\">"
        "<rect id=\"keep\" fill=\"&paint;\"/><text>&word; you</text></g>");

const std::string kPrefixes =
    "xmlns=\"http://www.w3.org/2000/svg\" "
    "xmlns:s=\"http://www.w3.org/2000/svg\"";

INSTANTIATE_TEST_SUITE_P(
    Edits, WholeTextTest,
    testing::Values(
        WholeTextCase{"EntityValue", kEntitySource, {{{"\"red\"", "\"blue\""}}}},
        WholeTextCase{"DeclarationWithoutEnd",
                      kEntitySource,
                      {{{"]>", "]"}, false}, {{"\"Hi\"", "\"Ho\""}, false}, {{"]<svg", "]><svg"}}}},
        WholeTextCase{"EntityWithMarkup",
                      kEntitySource,
                      {{{"\"Hi\"", "\"<tspan>a</tspan>\""}}, {{"<tspan>a", "<tspan>b"}}}},
        WholeTextCase{"EntityRemoved", kEntitySource, {{{"<!ENTITY word \"Hi\">", ""}}}},
        WholeTextCase{"DoctypeAdded",
                      InSvg("<rect id=\"keep\" fill=\"&paint;\"/>"),
                      {{{"<svg", "<!DOCTYPE svg [<!ENTITY paint \"red\">]><svg"}}}},
        WholeTextCase{"DoctypeBehindTheRoot",
                      InSvg("<rect id=\"keep\"/>"),
                      {{{"</svg>", "</svg><!DOCTYPE svg>"}},
                       {{"<rect ", "<rect x=\"1\" "}},
                       {{"<!DOCTYPE svg>", "<!--a-->"}}}},
        WholeTextCase{"RootBecomesSelfClosing",
                      "<svg xmlns='http://www.w3.org/2000/svg'><rect/></svg>",
                      {{{"><rect/></svg>", "/>"}}}},
        WholeTextCase{
            "RootPrefix",
            "<svg " + kPrefixes + "><style>svg { opacity: 0.5 }</style><rect id=\"keep\"/></svg>",
            {{{"<svg", "<s:svg"}, false}, {{"</svg>", "</s:svg>"}}}},
        WholeTextCase{"RootPrefixAndDeclaration",
                      InSvg("<style>svg { opacity: 0.5 }</style><rect id=\"keep\"/>"),
                      {{{"<svg ", "<s:svg xmlns:s=\"http://www.w3.org/2000/svg\" "}, false},
                       {{"</svg>", "</s:svg>"}}}}),
    [](const testing::TestParamInfo<WholeTextCase>& info) { return info.param.name; });

/// A type selector names the element, not its prefix.
TEST(WholeText, TypeSelectorMatchesTheRootWithANewPrefix) {
  SourceView view = OpenView("<svg " + kPrefixes + "><style>svg { opacity: 0.5 }</style></svg>");
  const SVGElement root = view.document().svgElement();
  EXPECT_THAT(root.getComputedStyle().opacity.get(), Optional(0.5));
  (void)ApplyToPane(view, {"<svg", "<s:svg"});
  EXPECT_THAT(ApplyToPane(view, {"</svg>", "</s:svg>"}), IsAccepted());
  EXPECT_THAT(view.document().svgElement(), IsElement(root));
  EXPECT_THAT(root.tagName().toString(), Eq("s:svg"));
  EXPECT_THAT(root.getComputedStyle().opacity.get(), Optional(0.5));
}

/// Another name is another element, which cannot be the root.
TEST(WholeText, RootWithAnotherNameIsADraft) {
  SourceView view = OpenView(InSvg("<rect id=\"keep\"/>"));
  const SVGElement root = view.document().svgElement();
  (void)ApplyToPane(view, {"<svg", "<g"});
  EXPECT_THAT(ApplyToPane(view, {"</svg>", "</g>"}), IsSyntaxDraft());
  EXPECT_THAT(view.document().svgElement(), IsElement(root));
  EXPECT_THAT(root.tagName().toString(), Eq("svg"));
  EXPECT_THAT(OpenError(view.paneText()), Ne(std::nullopt));
  EXPECT_THAT(view.retryDrafts(), Eq(0u));
  EXPECT_THAT(view.latestDiagnostic(), Ne(std::nullopt));
}

/// No lengths fit if a node is missing. The next edit puts it back, because the text has it.
TEST(WholeText, EditRepairsATreeWithoutOneElement) {
  SourceView view = OpenView(InSvg("<a/><rect id=\"r\" x=\"1\"/>"));
  const SVGElement rect = Find(view, "#r");
  Registry& registry = view.document().registry();
  const Entity missing = Find(view, "a").entityHandle().entity();
  registry.get<donner::components::TreeComponent>(missing).remove(registry);
  const std::uint64_t revision = view.document().handle()->revision();

  EXPECT_THAT(ApplyToPane(view, {"x=\"1\"", "x=\"2\""}), IsAccepted());

  EXPECT_THAT(view.document().querySelector("#r"), Optional(IsElement(rect)));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, revision), IsEmpty());
}

/// While the user types, an edit of the declaration waits, and the whole text is read once when the
/// user pauses.
TEST(WholeText, DoctypeWaitsForAPauseWhileTyping) {
  const std::string source = kEntitySource;
  SourceView view = OpenView(source);
  const SVGElement keep = Find(view, "#keep");
  std::size_t end = source.find("red") + 3;
  std::string text = source;
  for (const char typed : std::string_view("dish")) {
    const SourceEditResult result = view.applyEdit(SourceEdit{
        .start = end, .end = end, .replacement = std::string(1, typed), .deferDraftRetry = true});
    EXPECT_THAT(result, IsSyntaxDraft());
    text.insert(end, 1, typed);
    ++end;
  }
  EXPECT_THAT(view.paneText(), Eq(text));
  EXPECT_THAT(keep.getAttribute("fill"), Optional(Eq("red")));

  view.resetBytesReadForTesting();
  EXPECT_THAT(view.retryDrafts(), Eq(1u));
  EXPECT_THAT(view.bytesReadForTesting(), testing::Le(3 * text.size()));
  EXPECT_THAT(view.sourceText(), Eq(text));
  EXPECT_THAT(keep.getAttribute("fill"), Optional(Eq("reddish")));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

}  // namespace
}  // namespace donner::svg::source
