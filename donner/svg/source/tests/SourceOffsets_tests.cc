/// @file
/// Offsets in the source pane and in the accepted text, elements at an offset, and edits of the
/// accepted text next to drafts.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/renderer/RenderingContext.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::Eq;
using testing::HasSubstr;
using testing::IsEmpty;
using testing::Ne;
using testing::Not;
using testing::Optional;

constexpr std::string_view kContent =
    "<rect id=\"a\"/>text<rect/><!--c--><rect/>"
    "<g id=\"g\"><circle r=\"1\"/><circle r=\"2\"/></g><rect id=\"z\"/>";

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

/// Edits of the source pane that stay drafts.
struct DraftCase {
  std::string name;
  std::vector<TextEdit> edits;

  friend std::ostream& operator<<(std::ostream& os, const DraftCase& param) {
    return os << param.name;
  }
};

class SourceOffsetsTest : public testing::TestWithParam<DraftCase> {
protected:
  SourceOffsetsTest() : view_(OpenView(InSvg(kContent))) {
    for (const TextEdit& edit : GetParam().edits) {
      EXPECT_THAT(ApplyToPane(view_, edit), IsSyntaxDraft());
    }
  }

  /// Whether the byte of the accepted text at \p offset is replaced by a draft.
  bool isInDraft(std::size_t offset) const {
    return std::ranges::any_of(view_.drafts().entries(), [offset](const SourceDraft& draft) {
      return draft.start <= offset && offset < draft.end;
    });
  }

  SourceView view_;
};

/// Bytes outside of drafts are the same in the pane, and their offsets can be converted both ways.
TEST_P(SourceOffsetsTest, AreTheSameBytes) {
  const std::string source(view_.sourceText());
  const std::string pane = view_.paneText();
  for (std::size_t offset = 0; offset < source.size(); ++offset) {
    if (isInDraft(offset)) {
      continue;
    }
    SCOPED_TRACE(offset);
    const std::size_t paneOffset = view_.documentToPaneOffset(offset);
    ASSERT_THAT(paneOffset, testing::Lt(pane.size()));
    EXPECT_THAT(pane.substr(paneOffset, 1), Eq(source.substr(offset, 1)));
    EXPECT_THAT(view_.paneToDocumentOffset(paneOffset), Eq(offset));
  }
  EXPECT_THAT(view_.documentToPaneOffset(source.size()), Eq(pane.size()));
}

/// The start of each tag outside of drafts leads to its element. Other offsets lead to none.
TEST_P(SourceOffsetsTest, LeadToTheElementOfTheTag) {
  std::vector<std::optional<SVGElement>> expected(view_.sourceText().size());
  std::vector<SVGElement> open{view_.document().svgElement()};
  while (!open.empty()) {
    const SVGElement element = open.back();
    open.pop_back();
    expected[view_.openingTagRange(element)->start.offset.value()] = element;
    for (auto child = element.firstChild(); child; child = child->nextSibling()) {
      open.push_back(*child);
    }
  }
  for (std::size_t offset = 0; offset < expected.size(); ++offset) {
    SCOPED_TRACE(offset);
    EXPECT_THAT(view_.elementAtOpeningOffset(offset), Eq(expected[offset]));
    if (!isInDraft(offset)) {
      EXPECT_THAT(view_.elementAtPaneOpeningOffset(view_.documentToPaneOffset(offset)),
                  Eq(expected[offset]));
    }
  }
  EXPECT_THAT(view_.elementAtOpeningOffset(expected.size()), Eq(std::nullopt));
}

INSTANTIATE_TEST_SUITE_P(
    Drafts, SourceOffsetsTest,
    testing::Values(DraftCase{"None", {}}, DraftCase{"Longer", {{"r=\"1\"", "r=100000"}}},
                    DraftCase{"Shorter", {{"r=\"1\"", "r="}}},
                    DraftCase{"Inserted", {{"text", "te<xt"}}},
                    DraftCase{"InTheFirstTag", {{"id=\"a\"", "id=abc"}}},
                    DraftCase{"InTheLastTag", {{"id=\"z\"", "id=zzz"}}},
                    DraftCase{"Several", {{"id=\"a\"", "id=abc"}, {"id=\"z\"", "id="}}}),
    [](const testing::TestParamInfo<DraftCase>& info) { return info.param.name; });

/// Drawing gives `<use>` children that are not in the text.
TEST(SourceOffsets, LeadToElementsBehindADrawnUse) {
  SourceView view = OpenView(
      InSvg("<rect id=\"a\" width=\"1\" height=\"1\"/><use href=\"#a\"/><circle id=\"c\"/>"));
  ParseWarningSink warnings = ParseWarningSink::Disabled();
  components::RenderingContext(view.document().registry()).instantiateRenderTree(false, warnings);
  for (const std::string_view selector : {"#a", "use", "#c"}) {
    SCOPED_TRACE(selector);
    const SVGElement element = Find(view.document(), selector);
    const std::optional<SourceRange> range = view.openingTagRange(element);
    ASSERT_THAT(range, Ne(std::nullopt));
    EXPECT_THAT(view.elementAtOpeningOffset(range->start.offset.value()),
                Optional(IsElement(element)));
  }
}

/// An edit of the accepted text in front of or behind a draft.
struct AcceptedEditCase {
  std::string name;
  TextEdit edit;
  std::string selector;  ///< Element that the edit changes.
  std::string value;     ///< Its new `class`.

  friend std::ostream& operator<<(std::ostream& os, const AcceptedEditCase& param) {
    return os << param.name;
  }
};

class AcceptedEditTest : public testing::TestWithParam<AcceptedEditCase> {};

TEST_P(AcceptedEditTest, KeepsTheDraft) {
  const auto& [name, edit, selector, value] = GetParam();
  SourceView view = OpenView(InSvg(kContent));
  const SVGElement element = Find(view.document(), selector);
  EXPECT_THAT(ApplyToPane(view, {"r=\"1\"", "r=100"}), IsSyntaxDraft());
  const std::string source(view.sourceText());
  const std::string pane = view.paneText();
  (void)view.takePendingByteDeltas();

  const std::size_t start = source.find(edit.needle);
  EXPECT_THAT(view.applyAcceptedDocumentEdit(start, start + edit.needle.size(), edit.replacement),
              IsAccepted());

  EXPECT_THAT(view.sourceText(), Eq(ApplyToText(source, edit)));
  EXPECT_THAT(view.paneText(), Eq(ApplyToText(pane, edit)));
  EXPECT_THAT(element.getAttribute("class"), Optional(Eq(value)));
  const std::vector<SourceByteDelta> deltas = view.takePendingByteDeltas();
  ASSERT_THAT(deltas, testing::SizeIs(1));
  EXPECT_THAT(deltas.front().start, Eq(start));
  EXPECT_THAT(deltas.front().oldText, Eq(edit.needle));
  EXPECT_THAT(deltas.front().newText, Eq(edit.replacement));

  EXPECT_THAT(ApplyToPane(view, {"r=100", "r=\"100\""}), IsAccepted());
  EXPECT_THAT(view.sourceText(), HasSubstr("<circle r=\"100\"/>"));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Places, AcceptedEditTest,
    testing::Values(
        AcceptedEditCase{"InFront", {"id=\"a\"", "id=\"a\" class=\"new\""}, "#a", "new"},
        AcceptedEditCase{"Behind", {"id=\"z\"", "id=\"z\" class=\"new\""}, "#z", "new"},
        AcceptedEditCase{"InTheParent", {"id=\"g\"", "id=\"g\" class=\"new\""}, "#g", "new"},
        AcceptedEditCase{
            "InTheNextElement", {"r=\"2\"", "r=\"2\" class=\"new\""}, "circle + circle", "new"}),
    [](const testing::TestParamInfo<AcceptedEditCase>& info) { return info.param.name; });

/// The text of a draft replaces accepted text, so an edit of that text has no place in the pane.
TEST(SourceOffsets, AcceptedEditOverADraftIsRefused) {
  SourceView view = OpenView(InSvg(kContent));
  EXPECT_THAT(ApplyToPane(view, {"r=\"1\"", "r=100"}), IsSyntaxDraft());
  (void)view.takePendingByteDeltas();
  const ViewState before = StateOf(view);
  for (const std::string_view changed :
       {"r=\"1\"", "<circle r=\"1\"/>", "<g id=\"g\"><circle r=\"1\"/><circle r=\"2\"/></g>"}) {
    SCOPED_TRACE(changed);
    const std::size_t start = view.sourceText().find(changed);
    const SourceEditResult result =
        view.applyAcceptedDocumentEdit(start, start + changed.size(), "");
    EXPECT_TRUE(result.refused);
    EXPECT_THAT(result, Not(IsAccepted()));
    EXPECT_THAT(result.failureReason, Eq(SourceEditFailureReason::OverlapsDraft));
    EXPECT_TRUE(result.diagnostic.has_value());
    EXPECT_THAT(StateOf(view), Eq(before));
  }
  EXPECT_THAT(view.takePendingByteDeltas(), IsEmpty());
  EXPECT_THAT(ApplyToPane(view, {"r=100", "r=\"100\""}), IsAccepted());
}

/// The new text can be a part of the text that the edit changes.
TEST(SourceOffsets, AcceptedEditWithAPartOfTheSourceText) {
  const std::string source = InSvg("<a/><b class=\"long enough to move the text\"/><c/>");
  const TextEdit edit{"<a/>", "<b class=\"long enough to move the text\"/>"};
  SourceView view = OpenView(source);
  const std::string_view text = view.sourceText();
  const std::size_t start = text.find(edit.needle);
  const std::string_view repeated = text.substr(text.find("<b"), edit.replacement.size());

  EXPECT_THAT(view.applyAcceptedDocumentEdit(start, start + edit.needle.size(), repeated),
              IsAccepted());

  EXPECT_THAT(view.sourceText(), Eq(ApplyToText(source, edit)));
  const std::vector<SourceByteDelta> deltas = view.takePendingByteDeltas();
  ASSERT_THAT(deltas, testing::SizeIs(1));
  EXPECT_THAT(deltas.front().newText, Eq(edit.replacement));
}

/// The content of an element that gets two insertions, one behind the other.
class RepeatedAcceptedInsertionTest : public testing::TestWithParam<std::string> {};

/// Whoever reads the changes only after the second insertion gets each text once.
TEST_P(RepeatedAcceptedInsertionTest, IsReportedOnce) {
  const std::string source = InSvg(GetParam());
  SourceView view = OpenView(source);
  std::size_t place = source.find("</g>");
  for (const std::string_view added : {"<a/>", "<b/>"}) {
    EXPECT_THAT(view.applyAcceptedDocumentEdit(place, place, added), IsAccepted());
    place += added.size();
  }
  EXPECT_THAT(view.sourceText(), Eq(ApplyToText(source, {"</g>", "<a/><b/></g>"})));

  std::string replayed = source;
  for (const SourceByteDelta& delta : view.takePendingByteDeltas()) {
    EXPECT_THAT(replayed.substr(delta.start, delta.oldLength), Eq(delta.oldText));
    replayed.replace(delta.start, delta.oldLength, delta.newText);
  }
  EXPECT_THAT(replayed, Eq(view.sourceText()));
}

INSTANTIATE_TEST_SUITE_P(Contents, RepeatedAcceptedInsertionTest,
                         testing::Values("<g></g>", "<g><c/></g>", "<g>text</g>"),
                         [](const testing::TestParamInfo<std::string>& info) {
                           return std::string(info.index == 0   ? "Empty"
                                              : info.index == 1 ? "Element"
                                                                : "Text");
                         });

/// A draft that was typed waits for another try, also if the edit needs a read of the whole text.
/// The declaration in the element is a reason for that.
TEST(SourceOffsets, AcceptedEditLeavesTheDraftWaiting) {
  for (const std::string_view declaration : {"", "<!DOCTYPE x>"}) {
    SCOPED_TRACE(testing::Message() << "with \"" << declaration << "\"");
    SourceView view = OpenView(InSvg("<g/>" + std::string(declaration) + "<b class=\"old\"/>"));
    EXPECT_THAT(ApplyToPane(view, {"<g/>", "<g>"}, /*whileTyping=*/true), IsSyntaxDraft());
    ASSERT_TRUE(view.hasDeferredDraftRetry());

    const std::size_t start = view.sourceText().find("old");
    EXPECT_THAT(view.applyAcceptedDocumentEdit(start, start + 3, "new"), IsAccepted());

    EXPECT_TRUE(view.hasDrafts());
    EXPECT_TRUE(view.hasDeferredDraftRetry());
  }
}

TEST(SourceOffsets, AcceptedEditOutsideOfTheTextIsRefused) {
  SourceView view = OpenView(InSvg(kContent));
  const ViewState before = StateOf(view);
  const std::size_t size = view.sourceText().size();
  for (const auto& [start, end] :
       {std::pair{size + 1, size + 1}, std::pair{size - 1, size + 1}, std::pair{size, size - 1}}) {
    const SourceEditResult result = view.applyAcceptedDocumentEdit(start, end, "x");
    EXPECT_TRUE(result.refused);
    EXPECT_THAT(result, Not(IsAccepted()));
  }
  EXPECT_THAT(StateOf(view), Eq(before));
  EXPECT_THAT(view.takePendingByteDeltas(), IsEmpty());
}

}  // namespace
}  // namespace donner::svg::source
