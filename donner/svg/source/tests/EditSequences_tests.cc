/// @file
/// Sequences of edits in which the text is not valid for a while. After each edit, the document
/// must be the one of a fresh parse as soon as the text is valid again.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::IsEmpty;
using testing::Ne;
using testing::Optional;

/// How the text of the pane changes to the next one.
enum class EditStyle {
  Smallest,   ///< One edit of the bytes that differ.
  WholeText,  ///< One edit of the whole text.
  Typed,      ///< One edit for each byte that differs, and a pause at the end.
};

std::ostream& operator<<(std::ostream& os, EditStyle style) {
  switch (style) {
    case EditStyle::Smallest: return os << "Smallest";
    case EditStyle::WholeText: return os << "WholeText";
    case EditStyle::Typed: return os << "Typed";
  }
  return os;
}

/// The smallest edit that changes \p before to \p after.
SourceEdit SmallestEdit(std::string_view before, std::string_view after) {
  const std::size_t shorter = std::min(before.size(), after.size());
  std::size_t prefix = 0;
  while (prefix < shorter && before[prefix] == after[prefix]) {
    ++prefix;
  }
  std::size_t suffix = 0;
  while (suffix < shorter - prefix &&
         before[before.size() - 1 - suffix] == after[after.size() - 1 - suffix]) {
    ++suffix;
  }
  return SourceEdit{
      .start = prefix,
      .end = before.size() - suffix,
      .replacement = std::string(after.substr(prefix, after.size() - suffix - prefix)),
  };
}

void Type(SourceView& view, const SourceEdit& edit) {
  for (std::size_t end = edit.end; end > edit.start; --end) {
    (void)view.applyEdit(
        SourceEdit{.start = end - 1, .end = end, .replacement = "", .deferDraftRetry = true});
  }
  std::size_t place = edit.start;
  for (const char typed : edit.replacement) {
    (void)view.applyEdit(SourceEdit{.start = place,
                                    .end = place,
                                    .replacement = std::string(1, typed),
                                    .deferDraftRetry = true});
    ++place;
  }
  (void)view.retryDrafts();
}

void ChangePane(SourceView& view, std::string_view after, EditStyle style) {
  const std::string before = view.paneText();
  switch (style) {
    case EditStyle::Smallest: (void)view.applyEdit(SmallestEdit(before, after)); return;
    case EditStyle::WholeText:
      (void)view.applyEdit(
          SourceEdit{.start = 0, .end = before.size(), .replacement = std::string(after)});
      return;
    case EditStyle::Typed: Type(view, SmallestEdit(before, after)); return;
  }
}

/// Compare \p view with a fresh parse of \p text, its pane.
void CheckAgainstFreshParse(SourceView& view, std::string_view text) {
  ASSERT_THAT(view.paneText(), Eq(text));
  if (OpenError(text).has_value()) {
    EXPECT_TRUE(view.hasDrafts());
    EXPECT_THAT(view.latestDiagnostic(), Ne(std::nullopt));
    return;
  }
  EXPECT_FALSE(view.hasDrafts());
  EXPECT_THAT(view.latestDiagnostic(), Eq(std::nullopt));
  EXPECT_THAT(view.sourceText(), Eq(text));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
  EXPECT_THAT(DifferencesInNodes(view), IsEmpty());
}

struct SequenceCase {
  std::string name;
  std::vector<std::string> contents;  ///< Content of the root element at first and after each edit.
  std::vector<std::string> kept;      ///< Selectors of the elements that stay the same object.

  friend std::ostream& operator<<(std::ostream& os, const SequenceCase& param) {
    return os << param.name;
  }
};

class EditSequenceTest : public testing::TestWithParam<std::tuple<SequenceCase, EditStyle>> {};

TEST_P(EditSequenceTest, IsTheSameAsAFreshParseAfterEachEdit) {
  const auto& [sequence, style] = GetParam();
  SourceView view = OpenView(InSvg(sequence.contents.front()));
  const SVGElement root = view.document().svgElement();
  std::vector<SVGElement> kept;
  for (const std::string& selector : sequence.kept) {
    kept.push_back(view.document().querySelector(selector).value());
  }

  for (std::size_t i = 1; i < sequence.contents.size(); ++i) {
    const std::string text = InSvg(sequence.contents[i]);
    SCOPED_TRACE(text);
    ChangePane(view, text, style);
    CheckAgainstFreshParse(view, text);
  }

  EXPECT_THAT(view.document().svgElement(), IsElement(root));
  for (std::size_t i = 0; i < kept.size(); ++i) {
    EXPECT_THAT(view.document().querySelector(sequence.kept[i]), Optional(IsElement(kept[i])))
        << sequence.kept[i];
  }
}

std::string SequenceName(const testing::TestParamInfo<EditSequenceTest::ParamType>& info) {
  return std::get<0>(info.param).name + "_" + testing::PrintToString(std::get<1>(info.param));
}

const auto kAllStyles =
    testing::Values(EditStyle::Smallest, EditStyle::WholeText, EditStyle::Typed);

INSTANTIATE_TEST_SUITE_P(
    Tags, EditSequenceTest,
    testing::Combine(
        testing::Values(
            SequenceCase{"InsertBetweenTheHalvesOfARename",
                         {"<g><rect/></g>", "<g><rect/></gabc>", "<g><rect/></gabc><circle/>",
                          "<gabc><rect/></gabc><circle/>"},
                         {"rect"}},
            SequenceCase{"SplitAGroup",
                         {"<g><rect/><circle/></g>", "<g><rect/></g><g><circle/></g>",
                          "<g><rect/><circle/></g>"},
                         {"rect"}},
            SequenceCase{"RepeatAnElement",
                         {"<g><rect/></g>", "<g><rect/></g><g><rect/></g>"},
                         {"g", "rect"}},
            SequenceCase{"RepeatAnEmptyElement",
                         {"<g x='1'/><g x='2'/>", "<g x='1'/><g x='3'/><g x='2'/>"},
                         {"g"}},
            SequenceCase{"RepeatAText", {"<text>a</text>", "<text>a</text><text>b</text>"}, {}},
            SequenceCase{
                "ChangeTextWithoutIds",
                {"<circle/><text>a</text><ellipse/>", "<circle/><text>a<!--b--></text><ellipse/>",
                 "<circle/><text>b</text><ellipse/>"},
                {"circle", "text", "ellipse"}}),
        kAllStyles),
    SequenceName);

INSTANTIATE_TEST_SUITE_P(
    Comments, EditSequenceTest,
    testing::Combine(
        testing::Values(
            SequenceCase{
                "AroundTheEndOfAnotherComment",
                {"<g id='g1'><!-- note --><rect/></g>", "<!--<g id='g1'><!-- note --><rect/></g>",
                 "<!--<g id='g1'><!-- note --><rect/></g>-->", "<!--<g id='g1'><rect/></g>-->"},
                {}},
            SequenceCase{"WithTheEndOfAnotherCommentRemoved",
                         {"<g id='g1'><!-- note --><rect/></g><rect id='c'/>",
                          "<!--<g id='g1'><!-- note --><rect/></g><rect id='c'/>",
                          "<!--<g id='g1'><!-- note --><rect/></g>--><rect id='c'/>",
                          "<!--<g id='g1'><!-- note <rect/></g>--><rect id='c'/>"},
                         {"#c"}},
            SequenceCase{"BetweenGroups",
                         {"<g id='g1'><rect/></g><g id='g2'><rect/></g>",
                          "<g id='g1'><!--<rect/></g><g id='g2'><rect/></g>",
                          "<g id='g1'><!--<rect/></g><g id='g2'>--><rect/></g>",
                          "<g id='g1'><rect/></g><g id='g2'>--><rect/></g>",
                          "<g id='g1'><rect/></g><g id='g2'><rect/></g>"},
                         {"#g1"}},
            SequenceCase{"BetweenGroupsEndFirst",
                         {"<g id='g1'><rect/></g><g id='g2'><rect/></g>",
                          "<g id='g1'><rect/></g><g id='g2'>--><rect/></g>",
                          "<g id='g1'><!--<rect/></g><g id='g2'>--><rect/></g>",
                          "<g id='g1'><!--<rect/></g><g id='g2'><rect/></g>",
                          "<g id='g1'><rect/></g><g id='g2'><rect/></g>"},
                         {"#g1"}},
            SequenceCase{
                "BetweenNestedGroups",
                {"<g id='o'><g id='g'><rect/></g></g><g id='p'><g id='h'><path/></g></g>",
                 "<g id='o'><g id='g'><!--<rect/></g></g><g id='p'><g id='h'><path/></g></g>",
                 "<g id='o'><g id='g'><!--<rect/></g></g><g id='p'><g id='h'>--><path/></g>"
                 "</g>",
                 "<g id='o'><g id='g'><rect/></g></g><g id='p'><g id='h'><path/></g></g>"},
                {"#o", "#g"}},
            SequenceCase{"CloseThenOpen",
                         {"<rect id='a'/><rect id='b'/><rect id='c'/>",
                          "<rect id='a'/><rect id='b'/>--><rect id='c'/>",
                          "<!--<rect id='a'/><rect id='b'/>--><rect id='c'/>",
                          "<rect id='a'/><rect id='b'/>--><rect id='c'/>",
                          "<rect id='a'/><rect id='b'/><rect id='c'/>"},
                         {"#c"}},
            SequenceCase{"AroundTspan",
                         {"<text id='t'>a<tspan id='s'>b</tspan>c</text>",
                          "<text id='t'>a<!--<tspan id='s'>b</tspan>c</text>",
                          "<text id='t'>a<!--<tspan id='s'>b</tspan>-->c</text>",
                          "<text id='t'>a<tspan id='s'>b</tspan>-->c</text>",
                          "<text id='t'>a<tspan id='s'>b</tspan>c</text>"},
                         {"#t"}},
            SequenceCase{
                "WithoutIds",
                {"<circle/><g/><rect/><g/><ellipse/>", "<circle/><g/><!--<rect/><g/><ellipse/>",
                 "<circle/><g/><!--<rect/>--><g/><ellipse/>",
                 "<circle/><g/><rect/>--><g/><ellipse/>", "<circle/><g/><rect/><g/><ellipse/>"},
                {"circle", "ellipse"}}),
        kAllStyles),
    SequenceName);

/// The first edit covers the end of the opening tag of the root element and leaves out a quote. The
/// repair updates everything that waits, the attributes of the root element included.
TEST(EditSequences, RepairUpdatesTheAttributesOfTheRoot) {
  const std::string start =
      "<svg xmlns='http://www.w3.org/2000/svg' width='10'>"
      "<g id='g'><rect x='1'/></g></svg>";
  SourceView view = OpenView(start);
  const SVGElement root = view.document().svgElement();
  std::string text = start;
  for (const TextEdit& edit : {TextEdit{"10'><g id='g'>", "20'><g id='h>"},
                               TextEdit{"x='1'", "x='2'"}, TextEdit{"id='h>", "id='h'>"}}) {
    SCOPED_TRACE(edit.replacement);
    text = ApplyToText(text, edit);
    (void)ApplyToPane(view, edit);
    CheckAgainstFreshParse(view, text);
  }
  EXPECT_THAT(view.document().svgElement(), IsElement(root));
  EXPECT_THAT(root.getAttribute("width"), Optional(Eq("20")));
}

}  // namespace
}  // namespace donner::svg::source
