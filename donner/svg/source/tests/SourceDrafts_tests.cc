/// @file
/// What a view says about text that is not accepted, and invalid values that are accepted.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/tests/DomErrorTestUtils.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/SVGRectElement.h"
#include "donner/svg/properties/PropertyRegistry.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::svg::source {
namespace {

using testing::ElementsAre;
using testing::Eq;
using testing::Field;
using testing::IsEmpty;
using testing::Le;
using testing::Optional;
using testing::SizeIs;

SVGElement Find(SVGDocument& document, std::string_view selector) {
  return document.querySelector(selector).value();
}

/// More broken places than the view keeps apart. No text is lost, and all can be repaired.
TEST(SourceDrafts, MoreThanTheListKeeps) {
  constexpr std::size_t kCount = SourceDraftList::kMaxDrafts + 6;
  std::string content;
  for (std::size_t i = 0; i < kCount; ++i) {
    content += "<rect id=\"r" + std::to_string(i) + "\"/><path/>";
  }
  SourceView view = OpenView(InSvg(content));
  std::string expected = view.paneText();
  const auto editAll = [&view, &expected](const std::string& needle, const std::string& text) {
    for (std::size_t i = 0; i < kCount; ++i) {
      const std::string id = "\"r" + std::to_string(i) + "\"";
      const TextEdit edit{id + needle, id + text};
      (void)ApplyToPane(view, edit);
      expected = ApplyToText(expected, edit);
      ASSERT_THAT(view.paneText(), Eq(expected)) << "Edit " << i;
    }
  };

  editAll("/>", " fill/>");
  EXPECT_THAT(view.drafts().entries(), SizeIs(Le(SourceDraftList::kMaxDrafts)));
  EXPECT_THAT(view.sourceText(), Eq(InSvg(content)));

  editAll(" fill/>", " x=\"1\"/>");
  EXPECT_THAT(view.sourceText(), Eq(expected));
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0), IsEmpty());
}

struct DiagnosticCase {
  std::string name;
  TextEdit edit;

  friend std::ostream& operator<<(std::ostream& os, const DiagnosticCase& param) {
    return os << param.name;
  }
};

class DiagnosticTest : public testing::TestWithParam<DiagnosticCase> {};

/// The error is the one of a new document with the text of the pane, until the text is repaired.
TEST_P(DiagnosticTest, IsThereUntilTheTextIsRepaired) {
  SourceView view = OpenView(InSvg(
      "<rect id=\"a\" title=\"a&#65;b\"/><text id=\"t\">c&#65;d</text><!--note--><path d=\"\"/>"));
  const TextEdit& edit = GetParam().edit;
  EXPECT_THAT(ApplyToPane(view, edit), IsSyntaxDraft());
  const std::optional<ParseDiagnostic> expected = OpenError(view.paneText());
  ASSERT_THAT(expected, testing::Ne(std::nullopt));
  EXPECT_THAT(view.latestDiagnostic(),
              Optional(testing::Field("reason", &ParseDiagnostic::reason, Eq(expected->reason))));

  EXPECT_THAT(ApplyToPane(view, {edit.replacement, edit.needle}), IsAccepted());
  EXPECT_THAT(view.latestDiagnostic(), Eq(std::nullopt));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
  EXPECT_THAT(DifferencesInNodes(view), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(
    Edits, DiagnosticTest,
    testing::Values(DiagnosticCase{"ReferenceInAttribute", {"a&#65;b", "a&#65b"}},
                    DiagnosticCase{"ReferenceInText", {"c&#65;d", "c&#65d"}},
                    DiagnosticCase{"AttributeWithoutValue", {"<path d=\"\"", "<path d"}},
                    DiagnosticCase{"TagName", {"<path", "<%path"}},
                    DiagnosticCase{"CommentWithoutEnd", {"note-->", "note"}},
                    DiagnosticCase{"ClosingTag", {"</text>", "</test>"}}),
    [](const testing::TestParamInfo<DiagnosticCase>& info) { return info.param.name; });

/// The value of an attribute may be wrong for SVG. The text is accepted, and the attribute has no
/// effect until the value is right.
TEST(SourceDrafts, InvalidPresentationAttributeIsAccepted) {
  const std::string source =
      InSvg("<g fill=\"red\"><rect id=\"r\" fill=\"blue\" width=\"4\"/></g>");
  SourceView view = OpenView(source);
  const SVGRectElement rect = Find(view.document(), "#r").cast<SVGRectElement>();
  const auto fill = [&rect]() { return rect.getComputedStyle().fill.get(); };
  const auto blue = fill();

  EXPECT_THAT(ApplyToPane(view, {"blue", "blu"}), IsAccepted());
  EXPECT_THAT(rect.getAttribute("fill"), Optional(Eq("blu")));
  EXPECT_THAT(fill(), testing::Ne(blue));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
  EXPECT_THAT(ApplyToPane(view, {"width=\"4\"", "width=\"4zz\""}), IsAccepted());
  EXPECT_THAT(rect.computedWidth(), Eq(Lengthd(0)));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());

  EXPECT_THAT(ApplyToPane(view, {"\"blu\"", "\"blue\""}), IsAccepted());
  EXPECT_THAT(ApplyToPane(view, {"4zz", "4"}), IsAccepted());
  EXPECT_THAT(fill(), Eq(blue));
  EXPECT_THAT(rect.computedWidth(), Eq(Lengthd(4)));
  EXPECT_THAT(view.sourceText(), Eq(source));
  EXPECT_THAT(DifferencesFromFreshParse(view, 0), IsEmpty());
}

/// A refused edit does not take back an earlier change on the canvas.
TEST(SourceDrafts, KeepAnEarlierCanvasChange) {
  SourceView view = OpenView(InSvg("<rect id=\"e\"/>"));
  SVGElement rect = Find(view.document(), "#e");
  EXPECT_THAT(rect.setAttribute("transform", "translate(7 9)"), Succeeds());
  EXPECT_THAT(ApplyToPane(view, {"<rect", "<circle r"}), IsSyntaxDraft());

  EXPECT_THAT(Find(view.document(), "#e"), IsElement(rect));
  EXPECT_THAT(rect.type(), Eq(ElementType::Rect));
  EXPECT_THAT(rect.getAttribute("transform"), Optional(Eq("translate(7 9)")));
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<rect id=\"e\" transform=\"translate(7 9)\"/>")));
}

/// How text elsewhere is removed, so that a draft fits into the limit again.
struct RoomCase {
  std::string name;
  void (*makeRoom)(SourceView& view);
  bool hasOtherDraft = false;  ///< Whether there is a draft with another error.

  friend std::ostream& operator<<(std::ostream& os, const RoomCase& param) {
    return os << param.name;
  }
};

const TextEdit kRemoveRect{"<rect id=\"r\" width=\"1234567890\"/>", ""};

void RemoveRectAtOnce(SourceView& view) {
  EXPECT_THAT(ApplyToPane(view, kRemoveRect), IsAccepted());
}

void RemoveRectWhileTyping(SourceView& view) {
  EXPECT_THAT(ApplyToPane(view, kRemoveRect, /*whileTyping=*/true), IsAccepted());
  EXPECT_THAT(view.retryDrafts(), Eq(0u));
}

void RemoveRectOnCanvas(SourceView& view) {
  Find(view.document(), "#r").remove();
}

class DraftThatFitsAgainTest : public testing::TestWithParam<RoomCase> {};

/// The text is wrong and too long. Once there is room for it, only the other error is left, which
/// does not stop the user from saving.
TEST_P(DraftThatFitsAgainTest, HasNoLimitError) {
  const std::string source = InSvg("<circle/><rect id=\"r\" width=\"1234567890\"/><a/><g/><path/>");
  SourceView::Options options;
  options.maximumSourceSize = source.size() + 10;
  SourceView view = OpenView(source, options);
  if (GetParam().hasOtherDraft) {
    EXPECT_THAT(ApplyToPane(view, {"<circle", "<circle b"}), IsSyntaxDraft());
  }
  EXPECT_THAT(ApplyToPane(view, {"<g/>", "<g k=\"123456789\" l/>"}), IsLimitDraft());
  EXPECT_THAT(view.hasLimitError(), Eq(true));

  GetParam().makeRoom(view);

  EXPECT_THAT(view.sourceText(), Eq(ApplyToText(source, kRemoveRect)));
  EXPECT_THAT(view.drafts().entries(), SizeIs(GetParam().hasOtherDraft ? 2 : 1));
  EXPECT_THAT(view.hasLimitError(), Eq(false));
  const std::optional<ParseDiagnostic> expected =
      OpenError(ApplyToText(ApplyToText(source, kRemoveRect), {"<g/>", "<g k=\"123456789\" l/>"}));
  ASSERT_THAT(expected, testing::Ne(std::nullopt));
  EXPECT_THAT(view.drafts().entries().back().diagnostic.reason, Eq(expected->reason));
}

INSTANTIATE_TEST_SUITE_P(
    Edits, DraftThatFitsAgainTest,
    testing::Values(RoomCase{"AtOnce", &RemoveRectAtOnce},
                    RoomCase{"WhileTyping", &RemoveRectWhileTyping},
                    RoomCase{"OnCanvas", &RemoveRectOnCanvas},
                    RoomCase{"AtOnceNextToAnotherDraft", &RemoveRectAtOnce, true},
                    RoomCase{"WhileTypingNextToAnotherDraft", &RemoveRectWhileTyping, true},
                    RoomCase{"OnCanvasNextToAnotherDraft", &RemoveRectOnCanvas, true}),
    [](const testing::TestParamInfo<RoomCase>& info) { return info.param.name; });

/// While the user types, drafts are not tried again. Pasted text ends that, also if it stays a
/// draft itself.
TEST(SourceDrafts, PastedDraftLetsOtherDraftsBeTriedAgain) {
  const std::string source = InSvg("<rect/><a/><path/>");
  SourceView::Options options;
  options.parseOptions.maximumTreeNodes = 1;
  while (options.parseOptions.maximumTreeNodes < 10 && OpenError(source, options)) {
    ++options.parseOptions.maximumTreeNodes;
  }
  SourceView view = OpenView(source, options);
  EXPECT_THAT(ApplyToPane(view, {"<path/>", "<path/><b/>"}, /*whileTyping=*/true), IsLimitDraft());
  EXPECT_THAT(ApplyToPane(view, {"<rect/>", ""}, /*whileTyping=*/true), IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<a/><path/>")));

  EXPECT_THAT(ApplyToPane(view, {"<a/>", "<a k/>"}), IsSyntaxDraft());

  EXPECT_THAT(view.sourceText(), Eq(InSvg("<a/><path/><b/>")));
  EXPECT_THAT(view.drafts().entries(), SizeIs(1));
  EXPECT_THAT(view.hasLimitError(), Eq(false));
  EXPECT_THAT(ApplyToPane(view, {"<a k/>", "<a/>"}), IsAccepted());
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0, options), IsEmpty());
}

/// A canvas edit that makes typed text valid changes the pane, and the document then accepts text
/// that the pane has already.
TEST(SourceDrafts, DeltasTellWhichOnesChangeThePane) {
  SourceView view = OpenView(InSvg("<rect x=\"1\"/>"));
  const std::size_t end = view.paneText().find("/>");
  EXPECT_THAT(view.applyEdit(SourceEdit{.start = end, .end = end, .replacement = " x=\"2\""}),
              IsSyntaxDraft());
  std::string pane = view.paneText();
  std::string source(view.sourceText());
  (void)view.takePendingByteDeltas();

  Find(view.document(), "rect").removeAttribute("x");

  EXPECT_THAT(view.paneText(), Eq(InSvg("<rect x=\"2\"/>")));
  EXPECT_THAT(view.sourceText(), Eq(view.paneText()));
  const std::vector<SourceByteDelta> deltas = view.takePendingByteDeltas();
  EXPECT_THAT(deltas, ElementsAre(Field(&SourceByteDelta::changesPane, true),
                                  Field(&SourceByteDelta::changesPane, false)));
  for (const SourceByteDelta& delta : deltas) {
    source.replace(delta.start, delta.oldLength, delta.newText);
    if (delta.changesPane) {
      pane.replace(delta.paneStart, delta.oldLength, delta.newText);
    }
  }
  EXPECT_THAT(source, Eq(view.sourceText()));
  EXPECT_THAT(pane, Eq(view.paneText()));
}

}  // namespace
}  // namespace donner::svg::source
