/// @file
/// What a view says about text that is not accepted, and invalid values that are accepted.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/ParseDiagnostic.h"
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

/// After one of two broken places is repaired, the view shows the error of the other one.
TEST(SourceDrafts, RepairLeavesTheDiagnosticOfTheOtherDraft) {
  const std::string source = InSvg("<a x=\"1\"/><b y=\"2\"/>");
  const TextEdit breakA{"x=\"1\"", "x=\"b\"a\""};
  const TextEdit breakB{"y=\"2\"", "y=2"};
  for (const auto& [repaired, other] : {std::pair(breakA, breakB), std::pair(breakB, breakA)}) {
    SCOPED_TRACE("Repair of " + repaired.replacement);
    SourceView view = OpenView(source);
    EXPECT_THAT(ApplyToPane(view, breakA), IsSyntaxDraft());
    EXPECT_THAT(ApplyToPane(view, breakB), IsSyntaxDraft());

    EXPECT_THAT(ApplyToPane(view, {repaired.replacement, repaired.needle}), IsAccepted());
    EXPECT_THAT(view.paneText(), Eq(ApplyToText(source, other)));
    const std::optional<ParseDiagnostic> expected = OpenError(view.paneText());
    const std::optional<ParseDiagnostic> diagnostic = view.latestDiagnostic();
    ASSERT_THAT(expected, testing::Ne(std::nullopt));
    ASSERT_THAT(diagnostic, testing::Ne(std::nullopt));
    EXPECT_THAT(diagnostic->reason, Eq(expected->reason));
    EXPECT_THAT(diagnostic->range.start.offset, Eq(expected->range.start.offset));

    EXPECT_THAT(ApplyToPane(view, {other.replacement, other.needle}), IsAccepted());
    EXPECT_THAT(view.latestDiagnostic(), Eq(std::nullopt));
    EXPECT_THAT(view.sourceText(), Eq(source));
    EXPECT_THAT(DifferencesInContent(view), IsEmpty());
  }
}

class RootWithoutEndTest : public testing::TestWithParam<bool> {};

/// Without the closing tag of the root element, an edit in another place is accepted, and the error
/// stays until the tag is there again. The parameter tells whether the user types.
TEST_P(RootWithoutEndTest, OtherEditsAreAccepted) {
  const std::string source = InSvg("<rect id=\"r\" x=\"1\"/>");
  SourceView view = OpenView(source);
  EXPECT_THAT(ApplyToPane(view, {"</svg>", ""}, GetParam()), IsSyntaxDraft());
  const std::optional<ParseDiagnostic> before = view.latestDiagnostic();
  ASSERT_THAT(before, testing::Ne(std::nullopt));

  EXPECT_THAT(ApplyToPane(view, {"x=\"1\"", "x=\"2\""}, GetParam()), IsAccepted());
  EXPECT_THAT(Find(view.document(), "#r").getAttribute("x"), Optional(Eq("2")));
  const std::string expected = ApplyToText(source, {"x=\"1\"", "x=\"2\""});
  EXPECT_THAT(view.sourceText(), Eq(expected));
  EXPECT_THAT(view.paneText(), Eq(ApplyToText(expected, {"</svg>", ""})));
  EXPECT_THAT(view.latestDiagnostic(),
              Optional(testing::Field("reason", &ParseDiagnostic::reason, Eq(before->reason))));

  const std::size_t end = view.paneText().size();
  EXPECT_THAT(
      view.applyEdit(SourceEdit{
          .start = end, .end = end, .replacement = "</svg>", .deferDraftRetry = GetParam()}),
      IsAccepted());
  EXPECT_THAT(view.latestDiagnostic(), Eq(std::nullopt));
  EXPECT_THAT(view.sourceText(), Eq(expected));
  EXPECT_THAT(DifferencesInContent(view), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Typing, RootWithoutEndTest, testing::Bool(),
                         [](const testing::TestParamInfo<bool>& info) {
                           return info.param ? "WhileTyping" : "AtOnce";
                         });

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

/// An element without a closing tag is read together with the text around it. An error in another
/// draft there is not the one of the element.
TEST(SourceDrafts, UnclosedElementKeepsItsErrorNextToAnotherDraft) {
  const std::string source = InSvg("<a/><b/><text>one</text>");
  const TextEdit unclosed{"<a/>", "<a>"};
  SourceView alone = OpenView(source);
  const SourceEditResult expected = ApplyToPane(alone, unclosed, /*whileTyping=*/true);
  ASSERT_THAT(expected, IsSyntaxDraft());
  ASSERT_THAT(expected.diagnostic, testing::Ne(std::nullopt));

  SourceView view = OpenView(source);
  EXPECT_THAT(ApplyToPane(view, {"one", "&#65d"}), IsSyntaxDraft());
  EXPECT_THAT(ApplyToPane(view, unclosed), IsSyntaxDraft());

  ASSERT_THAT(view.drafts().entries(), SizeIs(2));
  const ParseDiagnostic& diagnostic = view.drafts().entries().front().diagnostic;
  EXPECT_THAT(diagnostic.reason, Eq(expected.diagnostic->reason));
  EXPECT_THAT(diagnostic.kind, Eq(DiagnosticKind::UnclosedElement));
}

/// Two drafts in one text, so that each one is read together with the other. One of them is only
/// too long. It is accepted as soon as there is room, although the other one is still not valid.
TEST(SourceDrafts, ValidDraftIsAcceptedNextToABrokenOneInTheSameText) {
  const std::string source =
      InSvg("<rect id=\"r\" width=\"1234567890\"/><text id=\"t\">one two</text>");
  const TextEdit broken{"one", "&#65d"};
  const TextEdit longer{"two", "two1234567890"};
  SourceView::Options options;
  options.maximumSourceSize = source.size() + 10;
  SourceView view = OpenView(source, options);
  EXPECT_THAT(ApplyToPane(view, broken), IsSyntaxDraft());
  EXPECT_THAT(ApplyToPane(view, longer), IsLimitDraft());
  ASSERT_THAT(view.drafts().entries(), SizeIs(2));

  RemoveRectAtOnce(view);

  const std::string expected = ApplyToText(ApplyToText(source, kRemoveRect), longer);
  EXPECT_THAT(view.sourceText(), Eq(expected));
  EXPECT_THAT(view.paneText(), Eq(ApplyToText(expected, broken)));
  EXPECT_THAT(view.drafts().entries(), SizeIs(1));
  EXPECT_THAT(view.hasLimitError(), Eq(false));
  EXPECT_THAT(Find(view.document(), "#t").textContent(), Eq("one two1234567890"));
}

/// While the user types, drafts are not tried again. Pasted text ends that, also if it stays a
/// draft itself.
TEST(SourceDrafts, PastedDraftLetsOtherDraftsBeTriedAgain) {
  // The group keeps the drafts apart. Drafts that touch are one draft.
  const std::string source = InSvg("<rect/><a/><g/><path/>");
  SourceView::Options options;
  options.parseOptions.maximumTreeNodes = 1;
  while (options.parseOptions.maximumTreeNodes < 10 && OpenError(source, options)) {
    ++options.parseOptions.maximumTreeNodes;
  }
  SourceView view = OpenView(source, options);
  EXPECT_THAT(ApplyToPane(view, {"<path/>", "<path/><b/>"}, /*whileTyping=*/true), IsLimitDraft());
  EXPECT_THAT(ApplyToPane(view, {"<rect/>", ""}, /*whileTyping=*/true), IsAccepted());
  EXPECT_THAT(view.sourceText(), Eq(InSvg("<a/><g/><path/>")));

  EXPECT_THAT(ApplyToPane(view, {"<a/>", "<a k/>"}), IsSyntaxDraft());

  EXPECT_THAT(view.sourceText(), Eq(InSvg("<a/><g/><path/><b/>")));
  EXPECT_THAT(view.drafts().entries(), SizeIs(1));
  EXPECT_THAT(view.hasLimitError(), Eq(false));
  EXPECT_THAT(ApplyToPane(view, {"<a k/>", "<a/>"}), IsAccepted());
  EXPECT_THAT(DifferencesAfterSourceEdits(view, 0, options), IsEmpty());
}

/// A canvas edit that makes room for typed text changes the pane, and the document then accepts
/// text that the pane has already.
TEST(SourceDrafts, DeltasTellWhichOnesChangeThePane) {
  const std::string opened = InSvg("<rect id=\"r\" width=\"1234567890\"/><g/>");
  SourceView::Options options;
  options.maximumSourceSize = opened.size() + 10;
  SourceView view = OpenView(opened, options);
  EXPECT_THAT(ApplyToPane(view, {"<g/>", "<g k=\"123456789\"/>"}), IsLimitDraft());
  std::string pane = view.paneText();
  std::string source(view.sourceText());
  (void)view.takePendingByteDeltas();

  RemoveRectOnCanvas(view);

  EXPECT_THAT(view.paneText(), Eq(InSvg("<g k=\"123456789\"/>")));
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
