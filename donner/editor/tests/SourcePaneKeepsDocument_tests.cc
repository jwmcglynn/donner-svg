/// @file
/// An edit in the source pane changes the document that is open. It never opens the text again,
/// because that replaces every element, and with them the selection and the caches.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/ParseDiagnostic.h"
#include "donner/base/RcString.h"
#include "donner/editor/DocumentSyncController.h"
#include "donner/editor/EditorApp.h"
#include "donner/editor/EditorCommand.h"
#include "donner/editor/SourceEditIntent.h"
#include "donner/editor/SourceSync.h"
#include "donner/editor/TextEditor.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::editor {
namespace {

using svg::source::DifferencesInContent;
using svg::source::IsElement;
using svg::source::TextEdit;
using testing::Eq;
using testing::IsEmpty;
using testing::Lt;
using testing::Ne;
using testing::Optional;

constexpr float kWhileTyping = 0.0f;
constexpr float kPause = 0.2f;

constexpr std::string_view kEntitySvg =
    R"(<!DOCTYPE svg [<!ENTITY paint "red">]><svg xmlns="http://www.w3.org/2000/svg">)"
    R"(<rect id="r" fill="&paint;"/><g id="g"><path id="p"/></g></svg>)";
constexpr std::string_view kPlainSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" fill="red"/>)"
    R"(<g id="g"><path id="p"/></g></svg>)";

/// An open document with the elements it had at first.
class SourcePaneTest : public testing::Test {
protected:
  void load(std::string_view source) {
    ASSERT_TRUE(app_.loadFromString(source));
    app_.setCleanSourceText(source);
    textEditor_.setText(source);
    textEditor_.resetTextChanged();
    controller_.resetForLoadedDocument(std::string(source));
    generation_ = app_.document().documentGeneration();
    elements_ = {document().svgElement(), find("#r"), find("#g"), find("#p")};
    app_.setSelection(find("#p"));
  }

  svg::SVGDocument& document() { return app_.document().document(); }

  svg::SVGElement find(std::string_view selector) {
    return document().querySelector(selector).value();
  }

  /// Replace text in the pane without a dispatch.
  void change(const TextEdit& edit) {
    const std::size_t start = textEditor_.getText().find(edit.needle);
    ASSERT_THAT(start, Ne(std::string::npos)) << edit.needle;
    textEditor_.setSelection(textEditor_.getCoordinatesAtByteOffset(start),
                             textEditor_.getCoordinatesAtByteOffset(start + edit.needle.size()));
    textEditor_.insertText(edit.replacement);
  }

  void frame(float seconds) { controller_.handleTextEdits(app_, textEditor_, seconds); }

  void expectSameDocument() {
    EXPECT_TRUE(app_.document().queue().empty());
    EXPECT_FALSE(app_.flushFrame());
    EXPECT_THAT(app_.document().documentGeneration(), Eq(generation_));
    EXPECT_THAT(
        (std::vector<svg::SVGElement>{document().svgElement(), find("#r"), find("#g"), find("#p")}),
        testing::ElementsAre(IsElement(elements_[0]), IsElement(elements_[1]),
                             IsElement(elements_[2]), IsElement(elements_[3])));
    EXPECT_THAT(app_.selectedElement(), Optional(IsElement(elements_[3])));
  }

  void expectText(std::string_view text) {
    EXPECT_THAT(app_.document().paneText(), Eq(text));
    EXPECT_THAT(app_.document().sourceText(), Eq(text));
    EXPECT_FALSE(app_.document().hasDrafts());
    EXPECT_THAT(app_.document().lastParseError(), Eq(std::nullopt));
    EXPECT_THAT(DifferencesInContent(app_.document().sourceView()), IsEmpty());
  }

  EditorApp app_;
  TextEditor textEditor_;
  DocumentSyncController controller_{std::string()};
  std::uint64_t generation_ = 0;
  std::vector<svg::SVGElement> elements_;
};

struct PaneEditCase {
  std::string name;
  std::string_view source;
  TextEdit edit;

  friend std::ostream& operator<<(std::ostream& os, const PaneEditCase& param) {
    return os << param.name;
  }
};

class SourcePaneEditTest : public SourcePaneTest,
                           public testing::WithParamInterface<PaneEditCase> {};

TEST_P(SourcePaneEditTest, KeepsTheDocument) {
  load(GetParam().source);
  if (HasFatalFailure()) {
    return;
  }
  change(GetParam().edit);
  frame(kWhileTyping);
  frame(kPause);

  expectSameDocument();
  expectText(textEditor_.getText());

  // Undo gives the old text back, and again the same document.
  app_.undo();
  EXPECT_TRUE(app_.flushFrame());
  expectSameDocument();
  expectText(GetParam().source);
}

INSTANTIATE_TEST_SUITE_P(
    Edits, SourcePaneEditTest,
    testing::Values(
        PaneEditCase{"Attribute", kPlainSvg, {"red", "blue"}},
        PaneEditCase{
            "AttributeInADocumentWithEntities", kEntitySvg, {"id=\"g\"", "id=\"g\" x=\"1\""}},
        PaneEditCase{"ElementInADocumentWithEntities", kEntitySvg, {"<g id", "<circle/><g id"}},
        PaneEditCase{"ReferenceReplaced", kEntitySvg, {"&paint;", "blue"}},
        PaneEditCase{"EntityValue", kEntitySvg, {"\"red\"", "\"blue\""}},
        PaneEditCase{"EntityAdded", kEntitySvg, {"]>", "<!ENTITY other \"blue\">]>"}},
        PaneEditCase{"DoctypeAdded", kPlainSvg, {"<svg", "<!DOCTYPE svg [<!ENTITY a \"b\">]><svg"}},
        PaneEditCase{
            "DoctypeRemoved",
            kEntitySvg,
            {R"(<!DOCTYPE svg [<!ENTITY paint "red">]><svg xmlns="http://www.w3.org/2000/svg"><rect id="r" fill="&paint;"/>)",
             R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" fill="red"/>)"}}),
    [](const testing::TestParamInfo<PaneEditCase>& info) { return info.param.name; });

// Only a read of the whole text can tell what a change of an entity does, and its cost grows with
// the document. It has to wait until the user pauses.
TEST_F(SourcePaneTest, TypingInAnEntityReadsTheWholeTextOnce) {
  std::string source(kEntitySvg);
  source.insert(source.find("<g id"), std::string(20'000, ' '));
  load(source);
  if (HasFatalFailure()) {
    return;
  }
  app_.document().sourceView().resetBytesReadForTesting();
  change({"\"red\"", "\"\""});
  frame(kWhileTyping);
  std::string typed;
  for (const char key : std::string_view("blue")) {
    change({"\"" + typed + "\"", "\"" + typed + key + "\""});
    typed += key;
    frame(kWhileTyping);
  }
  EXPECT_THAT(app_.document().sourceView().bytesReadForTesting(), Lt(source.size()));
  EXPECT_THAT(find("#r").getAttribute("fill"), Optional(RcString("red")));

  frame(kPause);

  EXPECT_THAT(app_.document().sourceView().bytesReadForTesting(), Lt(2 * source.size()));
  EXPECT_THAT(find("#r").getAttribute("fill"), Optional(RcString("blue")));
  expectSameDocument();
  expectText(textEditor_.getText());

  // Nothing is left to read at the next pause.
  app_.document().sourceView().resetBytesReadForTesting();
  frame(kPause);
  EXPECT_THAT(app_.document().sourceView().bytesReadForTesting(), Eq(0u));
}

// The document takes each key in a style sheet at once. Broken text in another place must not make
// each of them read the whole text.
TEST_F(SourcePaneTest, TypingInAStyleSheetNextToBrokenTextReadsTheWholeTextOnce) {
  std::string source = svg::source::ApplyToText(std::string(kPlainSvg),
                                                {"<g id", "<style>rect{x:1px}</style><g id"});
  // Not next to the broken text, because a try of that text reads the text around it as well.
  source.insert(source.find("<style"), std::string(20'000, ' '));
  load(source);
  if (HasFatalFailure()) {
    return;
  }
  change({"</g>", "</gabc>"});
  frame(kWhileTyping);
  frame(kPause);
  ASSERT_TRUE(app_.document().hasDrafts());

  app_.document().sourceView().resetBytesReadForTesting();
  for (const TextEdit& key : std::vector<TextEdit>{
           {"1px", "12px"}, {"12px", "123px"}, {"123px", "1234px"}, {"1234px", "12345px"}}) {
    change(key);
    frame(kWhileTyping);
    EXPECT_THAT(app_.document().sourceText(), testing::HasSubstr(key.replacement));
  }
  EXPECT_THAT(app_.document().sourceView().bytesReadForTesting(), Lt(source.size()));

  frame(kPause);
  EXPECT_THAT(app_.document().sourceView().bytesReadForTesting(), Lt(2 * source.size()));
  EXPECT_TRUE(app_.document().hasDrafts());
  EXPECT_THAT(app_.document().paneText(), Eq(textEditor_.getText()));
  expectSameDocument();
}

// The text gets valid with a key that does not touch the broken place, so the document takes it at
// the next pause and without another key.
TEST_F(SourcePaneTest, RepairInAnotherPlaceReachesTheDocumentAtThePause) {
  load(kPlainSvg);
  if (HasFatalFailure()) {
    return;
  }
  change({"</g>", "</gabc>"});
  frame(kWhileTyping);
  EXPECT_THAT(app_.document().lastParseError(), Ne(std::nullopt));
  change({"<g id", "<gabc id"});
  frame(kWhileTyping);
  frame(kPause);

  const std::string text = textEditor_.getText();
  expectText(text);
  EXPECT_THAT(find("#p"), IsElement(elements_[3]));
  EXPECT_THAT(app_.document().documentGeneration(), Eq(generation_));
}

TEST_F(SourcePaneTest, SwitchedOffStructuredEditingKeepsTheDocument) {
  app_.setStructuredEditingEnabled(false);
  load(kPlainSvg);
  if (HasFatalFailure()) {
    return;
  }
  change({"red", "blue"});
  frame(kPause);

  expectSameDocument();
  expectText(textEditor_.getText());
}

// Edits that do not fit the text say nothing. The text of the pane counts.
TEST_F(SourcePaneTest, IntentsThatDoNotGiveTheTextKeepTheDocument) {
  const std::size_t red = kPlainSvg.find("red");
  const std::string text = svg::source::ApplyToText(std::string(kPlainSvg), {"red", "green"});
  for (const std::vector<SourceEditIntent>& intents : {
           std::vector<SourceEditIntent>{
               {.offset = kPlainSvg.size() + 1, .removedLength = 1, .replacement = "x"}},
           std::vector<SourceEditIntent>{
               {.offset = red, .removedLength = 3, .replacement = "blue"}},
           std::vector<SourceEditIntent>{
               {.offset = red, .removedLength = 3, .replacement = "blue"},
               {.offset = kPlainSvg.size() + 9, .removedLength = 1, .replacement = "x"}},
       }) {
    load(kPlainSvg);
    if (HasFatalFailure()) {
      return;
    }
    std::string previous(kPlainSvg);
    std::optional<std::string> writeback;
    EXPECT_TRUE(
        DispatchSourceEditIntents(app_, intents, text, &previous, &writeback).dispatchedMutation);

    EXPECT_THAT(previous, Eq(text));
    expectSameDocument();
    expectText(text);
  }
}

// A command of the editor that the document cannot take must not stay behind as broken text.
TEST_F(SourcePaneTest, RefusedCommandLeavesNoText) {
  load(kPlainSvg);
  if (HasFatalFailure()) {
    return;
  }
  const std::vector<SourceEditIntent> edits = {
      {.offset = kPlainSvg.find("red"), .removedLength = 3, .replacement = "blue"},
      {.offset = kPlainSvg.find("<path"), .removedLength = 0, .replacement = "<"},
  };
  for (const std::size_t first : {0u, 1u}) {
    SCOPED_TRACE(first);
    EXPECT_THAT(CommitStructuredSourceEdits(app_, std::span(edits).subspan(first),
                                            app_.document().sourceVersion()),
                Eq(std::nullopt));
    expectSameDocument();
    expectText(kPlainSvg);
  }
}

/// Text with an element between the two that a command changes.
constexpr std::string_view kBrokenPathSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r" fill="red"/>)"
    R"(<path id="p" broken/><g id="g" fill="red"/></svg>)";

/// A pane with broken text between two elements.
class BrokenTextTest : public SourcePaneTest {
protected:
  void SetUp() override {
    load(accepted_);
    if (HasFatalFailure()) {
      return;
    }
    change({"id=\"p\"", "id=\"p\" broken"});
    frame(kWhileTyping);
    frame(kPause);
    ASSERT_THAT(app_.document().paneText(), Eq(kBrokenPathSvg));
    ASSERT_THAT(app_.document().sourceText(), Eq(accepted_));
  }

  void expectBrokenText() {
    EXPECT_THAT(app_.document().paneText(), Eq(kBrokenPathSvg));
    EXPECT_THAT(app_.document().sourceText(), Eq(accepted_));
    EXPECT_FALSE(app_.document().hasLimitError());
  }

  const std::string accepted_ =
      svg::source::ApplyToText(std::string(kBrokenPathSvg), {" broken", ""});
};

// The second edit is not valid, so the first one goes back, and the broken text stays.
TEST_F(BrokenTextTest, RefusedBatchKeepsIt) {
  const std::vector<SourceEditIntent> edits = {
      {.offset = kBrokenPathSvg.find("red"), .removedLength = 3, .replacement = "blue"},
      {.offset = kBrokenPathSvg.rfind("<g"), .removedLength = 0, .replacement = "<"},
  };
  EXPECT_THAT(CommitStructuredSourceEdits(app_, edits, app_.document().sourceVersion()),
              Eq(std::nullopt));

  expectBrokenText();
  expectSameDocument();
}

// A tool can apply its edits first, and record them together at its end.
TEST_F(BrokenTextTest, UndoOfEditsOnBothSidesKeepsIt) {
  const UndoStart start = app_.startUndoStep();
  for (const std::string_view selector : {"#r", "#g"}) {
    app_.applyMutation(EditorCommand::SetAttributeCommand(find(selector), "fill", "blue"));
    ASSERT_TRUE(app_.flushFrame());
  }
  app_.recordUndoStep("Change fills", start);
  (void)app_.flushFrame();
  ASSERT_THAT(app_.document().sourceText(), testing::Not(testing::HasSubstr("red")));

  app_.undo();
  ASSERT_TRUE(app_.flushFrame());

  expectBrokenText();
}

// The pane marks the broken text at its place after a command changed the text in front of it.
TEST_F(BrokenTextTest, MarkerFollowsItsTextAfterACommand) {
  const auto offsetInTag = [this] {
    const std::optional<ParseDiagnostic>& error = app_.document().lastParseError();
    return error.has_value() && error->range.start.offset.has_value()
               ? static_cast<std::ptrdiff_t>(*error->range.start.offset) -
                     static_cast<std::ptrdiff_t>(app_.document().paneText().find("<path"))
               : std::ptrdiff_t{-1};
  };
  const std::ptrdiff_t before = offsetInTag();
  ASSERT_THAT(before, testing::Ge(0));
  const std::uint64_t revision = app_.document().parseDiagnosticsRevision();

  app_.applyMutation(EditorCommand::SetAttributeCommand(find("#r"), "fill", "transparent"));
  ASSERT_TRUE(app_.flushFrame());

  EXPECT_THAT(offsetInTag(), Eq(before));
  EXPECT_THAT(app_.document().parseDiagnosticsRevision(), Ne(revision));
}

// A command that the document cannot take is not text that the user typed.
TEST_F(SourcePaneTest, RefusedStyleTextLeavesNoText) {
  constexpr std::string_view kStyle = "#r{fill:red}";
  const std::string source = svg::source::ApplyToText(
      std::string(kPlainSvg), {"<g id", "<style>" + std::string(kStyle) + "</style><g id"});
  load(source);
  if (HasFatalFailure()) {
    return;
  }
  const std::size_t maximum = app_.document().sourceView().maximumSourceSize();
  for (const std::string& replacement : {std::string("<"), std::string(maximum, 'x')}) {
    SCOPED_TRACE(replacement.size());
    app_.applyMutation(EditorCommand::SetTextContentWithSpansCommand(
        find("style"), "", {{.startOffset = 1, .endOffset = 2, .replacement = replacement}}));
    ASSERT_TRUE(app_.flushFrame());

    EXPECT_TRUE(app_.document().paneText() == source);
    EXPECT_FALSE(app_.document().hasDrafts());
    EXPECT_THAT(app_.document().lastParseError(), Ne(std::nullopt));
  }
}

// The document keeps the URL of its file also when the user replaces all of its text. No document
// is opened for that, so nothing sets the URL again.
TEST_F(SourcePaneTest, ReplacingTheWholeTextKeepsTheNameOfTheFile) {
  load(kPlainSvg);
  if (HasFatalFailure()) {
    return;
  }
  app_.setCurrentFilePath("drawing.svg");
  constexpr std::string_view kNewText =
      R"(<?xml version="1.0"?>
<svg xmlns="http://www.w3.org/2000/svg"><circle id="c"/><use href="drawing.svg#c"/></svg>)";
  change({std::string(kPlainSvg), std::string(kNewText)});
  frame(kWhileTyping);
  frame(kPause);

  EXPECT_THAT(app_.document().documentGeneration(), Eq(generation_));
  expectText(kNewText);
  EXPECT_THAT(document().resolveFragment("drawing.svg#c"), Optional(IsElement(find("#c"))));
  EXPECT_THAT(document().resolveFragment("drawing.svg#r"), Eq(std::nullopt));

  app_.undo();
  EXPECT_TRUE(app_.flushFrame());
  EXPECT_THAT(app_.document().documentGeneration(), Eq(generation_));
  EXPECT_THAT(document().resolveFragment("drawing.svg#r"), Optional(IsElement(find("#r"))));
}

}  // namespace
}  // namespace donner::editor
