/// @file
/// Sequences of edits in which the text is not valid for a while. After each edit, the document
/// must be the one of a fresh parse as soon as the text is valid again.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/svg/SVGCircleElement.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGRectElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::Gt;
using testing::IsEmpty;
using testing::Ne;
using testing::Optional;

/// How the text of the pane changes to the next one.
enum class EditStyle {
  Smallest,         ///< One edit of the bytes that differ, as late in the text as possible.
  SmallestInFront,  ///< One edit of the bytes that differ, as early in the text as possible.
  StartOfTags,  ///< One edit from the start of the tag in front to the end of the next tag name.
  WholeTags,    ///< One edit of the tags around the bytes that differ.
  WholeText,    ///< One edit of the whole text.
  Typed,        ///< One edit for each byte that differs, and a pause at the end.
};

std::ostream& operator<<(std::ostream& os, EditStyle style) {
  switch (style) {
    case EditStyle::Smallest: return os << "Smallest";
    case EditStyle::SmallestInFront: return os << "SmallestInFront";
    case EditStyle::StartOfTags: return os << "StartOfTags";
    case EditStyle::WholeTags: return os << "WholeTags";
    case EditStyle::WholeText: return os << "WholeText";
    case EditStyle::Typed: return os << "Typed";
  }
  return os;
}

/// How many bytes \p before and \p after have in common at the start, up to \p limit.
std::size_t CommonPrefix(std::string_view before, std::string_view after, std::size_t limit) {
  std::size_t length = 0;
  while (length < limit && before[length] == after[length]) {
    ++length;
  }
  return length;
}

/// How many bytes \p before and \p after have in common at the end, up to \p limit.
std::size_t CommonSuffix(std::string_view before, std::string_view after, std::size_t limit) {
  std::size_t length = 0;
  while (length < limit && before[before.size() - 1 - length] == after[after.size() - 1 - length]) {
    ++length;
  }
  return length;
}

/// The smallest edit that changes \p before to \p after. If there is more than one, it is the last
/// one in the text, or the first one if \p isLast is false.
SourceEdit SmallestEdit(std::string_view before, std::string_view after, bool isLast = true) {
  const std::size_t shorter = std::min(before.size(), after.size());
  std::size_t suffix = isLast ? 0 : CommonSuffix(before, after, shorter);
  const std::size_t prefix = CommonPrefix(before, after, shorter - suffix);
  if (isLast) {
    suffix = CommonSuffix(before, after, shorter - prefix);
  }
  return SourceEdit{
      .start = prefix,
      .end = before.size() - suffix,
      .replacement = std::string(after.substr(prefix, after.size() - suffix - prefix)),
  };
}

/// \p edit together with the tags around it, which it repeats.
///
/// @param edit Smallest edit.
/// @param before Text before the edit.
/// @param wholeTags Whether the last tag is repeated to its end, and not only to that of its name.
SourceEdit WithTagsAround(const SourceEdit& edit, std::string_view before, bool wholeTags) {
  const std::size_t start = before.rfind('<', edit.start);
  const std::size_t end =
      wholeTags ? before.find('>', edit.end) + 1 : before.find_first_of(" >", edit.end);
  return SourceEdit{
      .start = start,
      .end = end,
      .replacement = std::string(before.substr(start, edit.start - start)) + edit.replacement +
                     std::string(before.substr(edit.end, end - edit.end)),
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
    case EditStyle::SmallestInFront:
      (void)view.applyEdit(SmallestEdit(before, after, /*isLast=*/false));
      return;
    case EditStyle::StartOfTags:
    case EditStyle::WholeTags:
      (void)view.applyEdit(WithTagsAround(SmallestEdit(before, after), before,
                                          /*wholeTags=*/style == EditStyle::WholeTags));
      return;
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
    const std::string accepted(view.sourceText());
    const std::uint64_t revision = view.document().handle()->revision();
    ChangePane(view, text, style);
    CheckAgainstFreshParse(view, text);
    if (view.sourceText() != accepted) {
      EXPECT_THAT(view.document().handle()->revision(), Gt(revision));
    }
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

const auto kUsualStyles =
    testing::Values(EditStyle::Smallest, EditStyle::WholeText, EditStyle::Typed);

const auto kAllStyles =
    testing::Values(EditStyle::Smallest, EditStyle::SmallestInFront, EditStyle::StartOfTags,
                    EditStyle::WholeTags, EditStyle::WholeText, EditStyle::Typed);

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
        kUsualStyles),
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
            SequenceCase{"BetweenGroupsWithNeighbors",
                         {"<circle/><g id='g1'><rect/></g><g id='g2'><path/></g><ellipse/>",
                          "<circle/><g id='g1'><!--<rect/></g><g id='g2'><path/></g><ellipse/>",
                          "<circle/><g id='g1'><!--<rect/></g><g id='g2'>--><path/></g><ellipse/>",
                          "<circle/><g id='g1'><rect/></g><g id='g2'><path/></g><ellipse/>"},
                         {"circle", "#g1", "ellipse"}},
            SequenceCase{"DeleteInnerComment",
                         {"<circle/><g id='g'><!--note--><rect/></g><ellipse/>",
                          "<circle/><!--<g id='g'><!--note--><rect/></g>--><ellipse/>",
                          "<circle/><!--<g id='g'><rect/></g>--><ellipse/>",
                          "<circle/><g id='g'><rect/></g><ellipse/>"},
                         {"circle", "ellipse"}},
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
                {"circle", "ellipse"}},
            SequenceCase{
                "SplitInTwo", {"<!--hello-->", "<!--goodbye--><!--again-->", "<!--hello-->"}, {}},
            SequenceCase{"MoveEnd",
                         {"<!--<rect id='a'/><rect id='b'/>--><rect id='c'/>",
                          "<!--<rect id='a'/>--><rect id='b'/>--><rect id='c'/>",
                          "<!--<rect id='a'/>--><rect id='b'/><rect id='c'/>"},
                         {"#c"}},
            SequenceCase{"BothEndsAtOnce",
                         {"<rect id='a'/><rect id='b'/><rect id='c'/>",
                          "<rect id='a'/><!--<rect id='b'/>--><rect id='c'/>",
                          "<rect id='a'/><rect id='b'/><rect id='c'/>"},
                         {"#a", "#c"}},
            SequenceCase{"OpenAndUndo",
                         {"<rect id='a'/><rect id='b'/><rect id='c'/>",
                          "<!--<rect id='a'/><rect id='b'/><rect id='c'/>",
                          "<rect id='a'/><rect id='b'/><rect id='c'/>"},
                         {"#a", "#b", "#c"}},
            SequenceCase{"OpenBeforeOtherComment",
                         {"<rect id='a'/><!--note--><rect id='c'/>",
                          "<!--<rect id='a'/><!--note--><rect id='c'/>",
                          "<rect id='a'/><!--note--><rect id='c'/>"},
                         {"#c"}},
            SequenceCase{"RemoveEndThenStart",
                         {"<!--<rect id='a'/><rect id='b'/>--><rect id='c'/>",
                          "<!--<rect id='a'/><rect id='b'/><rect id='c'/>",
                          "<rect id='a'/><rect id='b'/><rect id='c'/>"},
                         {"#c"}},
            SequenceCase{"AtTheEndOfTheRoot",
                         {"<rect id='a'/><rect id='b'/>", "<rect id='a'/><!--<rect id='b'/>",
                          "<rect id='a'/><!--<rect id='b'/>-->", "<rect id='a'/><rect id='b'/>-->",
                          "<rect id='a'/><rect id='b'/>"},
                         {"#a"}},
            SequenceCase{"OnSeparateLines",
                         {"\n  <rect id='a'/>\n  <rect id='b'/>\n  <rect id='c'/>\n",
                          "\n  <!--<rect id='a'/>\n  <rect id='b'/>\n  <rect id='c'/>\n",
                          "\n  <!--<rect id='a'/>\n  <rect id='b'/>-->\n  <rect id='c'/>\n",
                          "\n  <rect id='a'/>\n  <rect id='b'/>-->\n  <rect id='c'/>\n",
                          "\n  <rect id='a'/>\n  <rect id='b'/>\n  <rect id='c'/>\n"},
                         {"#c"}},
            SequenceCase{
                "OneCharacterAtATime",
                {"\n<rect id='a'/>\n<rect id='b'/>\n", "\n<<rect id='a'/>\n<rect id='b'/>\n",
                 "\n<!<rect id='a'/>\n<rect id='b'/>\n", "\n<!-<rect id='a'/>\n<rect id='b'/>\n",
                 "\n<!--<rect id='a'/>\n<rect id='b'/>\n",
                 "\n<!--<rect id='a'/>-\n<rect id='b'/>\n",
                 "\n<!--<rect id='a'/>--\n<rect id='b'/>\n",
                 "\n<!--<rect id='a'/>-->\n<rect id='b'/>\n"},
                {"#b"}},
            SequenceCase{"InsideGroup",
                         {"<g id='g'><rect id='a'/><rect id='b'/></g><rect id='c'/>",
                          "<g id='g'><rect id='a'/><!--<rect id='b'/></g><rect id='c'/>",
                          "<g id='g'><rect id='a'/><!--<rect id='b'/>--></g><rect id='c'/>",
                          "<g id='g'><rect id='a'/><rect id='b'/>--></g><rect id='c'/>",
                          "<g id='g'><rect id='a'/><rect id='b'/></g><rect id='c'/>"},
                         {"#g", "#a", "#c"}},
            SequenceCase{"AroundGroup",
                         {"<g id='g'><rect id='a'/></g><rect id='c'/>",
                          "<!--<g id='g'><rect id='a'/></g><rect id='c'/>",
                          "<!--<g id='g'><rect id='a'/></g>--><rect id='c'/>",
                          "<!--<g id='g'><rect id='a'/></g><rect id='c'/>",
                          "<g id='g'><rect id='a'/></g><rect id='c'/>"},
                         {"#c"}}),
        kAllStyles),
    SequenceName);

/// The pane can replace its whole text although code made the elements, and the opening tag of the
/// root element, after the text was read.
TEST(EditSequences, CommentInAWholeTextThatCodeChangedBefore) {
  for (const EditStyle style : {EditStyle::Smallest, EditStyle::WholeTags, EditStyle::WholeText}) {
    SCOPED_TRACE(style);
    SourceView view = OpenView(R"(<svg xmlns="http://www.w3.org/2000/svg"/>)");
    SVGElement root = view.document().svgElement();
    SVGElement rect = SVGRectElement::Create(view.document());
    ASSERT_THAT(rect.setAttribute("id", "a"), Succeeds());
    ASSERT_THAT(root.appendChild(rect), Succeeds());
    ASSERT_THAT(root.setAttribute("id", "root"), Succeeds());
    ASSERT_THAT(root.appendChild(SVGCircleElement::Create(view.document())), Succeeds());

    std::string text = view.paneText();
    for (const TextEdit& edit :
         {TextEdit{"<circle", "<!--<circle"}, TextEdit{"</svg>", "--></svg>"}}) {
      text = ApplyToText(text, edit);
      SCOPED_TRACE(text);
      ChangePane(view, text, style);
      CheckAgainstFreshParse(view, text);
    }

    EXPECT_THAT(view.document().svgElement(), IsElement(root));
    EXPECT_THAT(view.document().querySelector("#a"), Optional(IsElement(rect)));
    EXPECT_THAT(view.document().querySelector("circle"), Eq(std::nullopt));
  }
}

/// The elements in the comment stay in the document until the comment has an end.
TEST(EditSequences, EditsBehindAnOpenCommentReachTheDocument) {
  SourceView view =
      OpenView(InSvg("<rect id='a' width='7'/><g id='g'><rect id='b' height='9'/></g>"
                     "<text id='t'>hi</text>"));
  const auto change = [&view](const TextEdit& edit) {
    const std::string before = view.paneText();
    return view.applyEdit(SmallestEdit(before, ApplyToText(before, edit)));
  };
  const auto valueOf = [&view](std::string_view selector, std::string_view name) {
    return view.document().querySelector(selector)->getAttribute(name);
  };
  const SVGElement group = view.document().querySelector("#g").value();
  EXPECT_THAT(change({"<rect id='a'", "<!--<rect id='a'"}), IsSyntaxDraft());

  EXPECT_THAT(change({"'7'", "'8'"}), IsAccepted());
  EXPECT_THAT(valueOf("#a", "width"), Optional(Eq("8")));
  EXPECT_THAT(change({"'9'", "'5'"}), IsAccepted());
  EXPECT_THAT(valueOf("#b", "height"), Optional(Eq("5")));
  EXPECT_THAT(change({" height", " y='4' height"}), IsAccepted());
  EXPECT_THAT(valueOf("#b", "y"), Optional(Eq("4")));
  EXPECT_THAT(change({"hi", "ho"}), IsAccepted());
  EXPECT_THAT(view.document().querySelector("#t")->textContent(), Eq("ho"));
  EXPECT_THAT(change({" width", " y='6' width"}), IsAccepted());
  EXPECT_THAT(valueOf("#a", "y"), Optional(Eq("6")));
  EXPECT_THAT(change({"<!--<", "<!--x<"}), IsSyntaxDraft());
  EXPECT_THAT(view.latestDiagnostic(), Ne(std::nullopt));

  EXPECT_THAT(change({"<g", "--><g"}), IsAccepted());
  EXPECT_THAT(view.document().querySelector("#a"), Eq(std::nullopt));
  EXPECT_THAT(view.document().querySelector("#g"), Optional(IsElement(group)));
  CheckAgainstFreshParse(view, InSvg("<!--x<rect id='a' y='6' width='8'/>-->"
                                     "<g id='g'><rect id='b' y='4' height='5'/></g>"
                                     "<text id='t'>ho</text>"));
}

TEST(EditSequences, RenameInFrontOfAnOpenCommentKeepsTheChildren) {
  SourceView view = OpenView(InSvg("<g id='g'><rect/></g><path/>"));
  const SVGElement rect = view.document().querySelector("rect").value();
  const std::size_t path = view.paneText().find("<path/>");
  EXPECT_THAT(view.applyEdit(SourceEdit{.start = path, .end = path, .replacement = "<!--"}),
              IsSyntaxDraft());

  EXPECT_THAT(ApplyToPane(view, {"</g", "</a"}), IsSyntaxDraft());
  EXPECT_THAT(ApplyToPane(view, {"<g ", "<a "}), IsAccepted());
  const std::optional<SVGElement> renamed = view.document().querySelector("#g");
  ASSERT_THAT(renamed, Ne(std::nullopt));
  EXPECT_THAT(renamed->tagName().name, Eq("a"));
  EXPECT_THAT(renamed->firstChild(), Optional(IsElement(rect)));

  EXPECT_THAT(ApplyToPane(view, {"</svg>", "--></svg>"}), IsAccepted());
  EXPECT_THAT(view.document().querySelector("#g"), Optional(IsElement(*renamed)));
  EXPECT_THAT(renamed->firstChild(), Optional(IsElement(rect)));
  CheckAgainstFreshParse(view, InSvg("<a id='g'><rect/></a><!--<path/>-->"));
}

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
