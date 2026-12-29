#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/ParseWarningSink.h"
#include "donner/base/RcString.h"
#include "donner/base/ThreadingConfig.h"
#include "donner/base/Transform.h"
#include "donner/base/Vector2.h"
#include "donner/editor/DocumentSyncController.h"
#include "donner/editor/EditorApp.h"
#include "donner/editor/SelectTool.h"
#include "donner/editor/ShapeTool.h"
#include "donner/editor/StrokeMarkerPrefabs.h"
#include "donner/editor/TextEditor.h"
#include "donner/editor/TextTool.h"
#include "donner/editor/UndoTimeline.h"
#include "donner/editor/tests/HeldDocumentAccess.h"
#include "donner/svg/SVGGraphicsElement.h"
#include "donner/svg/source/SourceView.h"

namespace donner::editor {
namespace {

using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Ne;
using ::testing::Not;
using ::testing::Optional;
using ::testing::SizeIs;

constexpr std::string_view kParitySvg =
    R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="200" height="200">
  <rect id="r1" x="10" y="10" width="30" height="30" fill="red"/>
  <circle id="c1" cx="120" cy="120" r="20" fill="blue"/>
</svg>)svg";

/// Elements nested more deeply than the editor accepts. The space at the end makes the text a step
/// of its own in the history, because only text without spaces joins the step before it.
std::string TooDeepElements() {
  std::string result;
  for (int i = 0; i < 400; ++i) {
    result += "<g>";
  }
  for (int i = 0; i < 400; ++i) {
    result += "</g>";
  }
  return result + " ";
}

/// Copy of \p text with the first \p needle replaced by \p replacement.
std::string Replaced(std::string text, std::string_view needle, std::string_view replacement) {
  const std::size_t offset = text.find(needle);
  EXPECT_NE(offset, std::string::npos) << needle;
  return offset == std::string::npos ? text : text.replace(offset, needle.size(), replacement);
}

/// Copy of \p text with \p inserted in front of the first \p needle.
std::string InsertedBefore(std::string text, std::string_view needle, std::string_view inserted) {
  return Replaced(std::move(text), needle, std::string(inserted) + std::string(needle));
}

class UndoParityHarness {
public:
  explicit UndoParityHarness(std::string_view svg = kParitySvg) : controller_(std::string(svg)) {
    EXPECT_TRUE(app_.loadFromString(svg));
    app_.setCleanSourceText(svg);
    textEditor_.setText(svg);
    textEditor_.resetTextChanged();
    textEditor_.setExternalHistoryHandler(TextEditor::ExternalHistoryHandler{
        .canUndo = [this]() { return app_.canUndo() || controller_.hasPendingSourceTextSync(); },
        .canRedo = [this]() { return app_.canRedo(); },
        .undo = [this]() { triggerUndo(); },
        .redo = [this]() { triggerRedo(); },
    });
  }

  void dragRectBy(double dx, double dy) {
    controller_.flushPendingTextEdits(app_, textEditor_);
    selectTool_.onMouseDown(app_, Vector2d(20.0, 20.0), MouseModifiers{});
    selectTool_.onMouseMove(app_, Vector2d(20.0 + dx, 20.0 + dy), /*buttonHeld=*/true);
    selectTool_.onMouseUp(app_, Vector2d(20.0 + dx, 20.0 + dy));
    EXPECT_TRUE(app_.flushFrame());
    controller_.applyPendingWritebacks(app_, selectTool_, textEditor_);
  }

  void replaceInSource(std::string_view needle, std::string_view replacement,
                       bool flushDebounce = true) {
    const std::string text = textEditor_.getText();
    const std::size_t pos = text.find(needle);
    ASSERT_NE(pos, std::string::npos) << needle;
    textEditor_.setSelection(textEditor_.getCoordinatesAtByteOffset(pos),
                             textEditor_.getCoordinatesAtByteOffset(pos + needle.size()));
    textEditor_.insertText(replacement);
    controller_.handleTextEdits(app_, textEditor_, /*deltaSeconds=*/0.0f);
    if (flushDebounce) {
      controller_.handleTextEdits(app_, textEditor_, /*deltaSeconds=*/0.2f);
    }
    (void)app_.flushFrame();
    controller_.applyPendingWritebacks(app_, selectTool_, textEditor_);
  }

  void triggerUndo() {
    controller_.flushPendingTextEdits(app_, textEditor_);
    app_.undo();
    (void)app_.flushFrame();
    controller_.applyPendingWritebacks(app_, selectTool_, textEditor_);
  }

  void triggerRedo() {
    controller_.flushPendingTextEdits(app_, textEditor_);
    app_.redo();
    (void)app_.flushFrame();
    controller_.applyPendingWritebacks(app_, selectTool_, textEditor_);
  }

  /// Apply queued canvas edits and show them in the source pane, as one frame of the shell does.
  void finishFrame() {
    (void)app_.flushFrame();
    controller_.applyPendingWritebacks(app_, selectTool_, textEditor_);
  }

  /// Type \p text at \p offset of the pane. The text waits for a pause in typing when an earlier
  /// change was sent just before.
  void typeAt(std::size_t offset, std::string_view text) {
    textEditor_.setCursorPosition(textEditor_.getCoordinatesAtByteOffset(offset));
    textEditor_.insertText(text);
    controller_.handleTextEdits(app_, textEditor_, /*deltaSeconds=*/0.0f);
  }

  /// Let the pause in typing pass that sends waiting text to the document.
  void pauseTyping() {
    controller_.handleTextEdits(app_, textEditor_, /*deltaSeconds=*/0.2f);
    finishFrame();
  }

  /// Type \p text in front of the first \p needle of the pane.
  void typeBefore(std::string_view needle, std::string_view text) {
    const std::size_t offset = textEditor_.getText().find(needle);
    ASSERT_NE(offset, std::string::npos) << needle;
    typeAt(offset, text);
  }

  /// Send waiting text to the document after a pause in typing, without applying canvas edits.
  void pauseTypingDuringRender() {
    controller_.handleTextEdits(app_, textEditor_, /*deltaSeconds=*/0.2f);
  }

  /// Drag from \p start by \p dx, and finish the frame. The editor may refuse the edit.
  void dragFrom(const Vector2d& start, double dx) {
    const Vector2d end = start + Vector2d(dx, 0.0);
    selectTool_.onMouseDown(app_, start, MouseModifiers{});
    selectTool_.onMouseMove(app_, end, /*buttonHeld=*/true);
    selectTool_.onMouseUp(app_, end);
    finishFrame();
  }

  /// Drag from \p start by \p dx during a render: the queue keeps the edit of the document.
  void dragDuringRender(const Vector2d& start, double dx) {
    const Vector2d end = start + Vector2d(dx, 0.0);
    selectTool_.onMouseDown(app_, start, MouseModifiers{});
    selectTool_.onMouseMove(app_, end, /*buttonHeld=*/true);
    selectTool_.onMouseUp(app_, end);
  }

  /// Open a text session of \p tool at a place without a shape, and enter \p text on the canvas.
  void openTextSession(TextTool& tool, std::string_view text) {
    MouseModifiers doubleClick;
    doubleClick.doubleClick = true;
    const Vector2d point(60.0, 160.0);
    tool.onMouseDown(app_, point, doubleClick);
    tool.onMouseUp(app_, point);
    ASSERT_TRUE(tool.isEditing());
    enterText(tool, text);
  }

  /// Enter \p text in the open session of \p tool.
  void enterText(TextTool& tool, std::string_view text) {
    for (const char character : text) {
      tool.insertCodepoint(app_, static_cast<char32_t>(character));
    }
    finishFrame();
  }

  /// Undo step by step from the last of \p texts to the first, and redo back to the last.
  void expectUndoAndRedoThrough(const std::vector<std::string>& texts) {
    expectPane(texts.back());
    for (std::size_t step = texts.size() - 1; step > 0; --step) {
      SCOPED_TRACE("Undo of step " + std::to_string(step));
      triggerUndo();
      expectPane(texts[step - 1]);
    }
    for (std::size_t step = 1; step < texts.size(); ++step) {
      SCOPED_TRACE("Redo of step " + std::to_string(step));
      triggerRedo();
      expectPane(texts[step]);
    }
  }

  /// Undo from the last of \p texts to the first, and redo back to the last. One step can cover
  /// several of the texts, as for keys typed in a row, but it must end at one of them.
  void expectUndoAndRedoWithin(const std::vector<std::string>& texts) {
    const auto indexOfPane = [this, &texts]() {
      std::size_t index = 0;
      while (index < texts.size() && texts[index] != textEditor_.getText()) {
        ++index;
      }
      return index;
    };
    expectPane(texts.back());
    std::size_t index = texts.size() - 1;
    while (index > 0) {
      triggerUndo();
      const std::size_t next = indexOfPane();
      ASSERT_LT(next, index) << "wrong text after undo: " << textEditor_.getText();
      expectPane(texts[next]);
      index = next;
    }
    while (index + 1 < texts.size()) {
      triggerRedo();
      const std::size_t next = indexOfPane();
      ASSERT_GT(next, index) << "wrong text after redo: " << textEditor_.getText();
      ASSERT_LT(next, texts.size()) << "wrong text after redo: " << textEditor_.getText();
      expectPane(texts[next]);
      index = next;
    }
  }

  void select(std::string_view selector) {
    const std::optional<svg::SVGElement> element =
        app_.document().document().querySelector(selector);
    ASSERT_THAT(element, Ne(std::nullopt)) << selector;
    app_.setSelection(*element);
  }

  /// Draw a rectangle that the last drag frame leaves at \p lastFrame and the release at
  /// \p release.
  void drawRectangle(const Vector2d& from, const Vector2d& lastFrame, const Vector2d& release) {
    ShapeTool tool(ShapeKind::Rectangle);
    tool.onMouseDown(app_, from, MouseModifiers{});
    tool.onMouseDrag(app_, lastFrame, MouseModifiers{});
    finishFrame();
    tool.onMouseUp(app_, release);
    finishFrame();
  }

  /// Expect that the pane and the document's text for it are both \p expected.
  void expectPane(std::string_view expected) {
    EXPECT_THAT(textEditor_.getText(), Eq(expected));
    EXPECT_THAT(app_.document().paneText(), Eq(expected));
  }

  /// Undo and redo all steps between \p texts, the texts of the pane from the first to the current.
  void expectUndoAndRedo(const std::vector<std::string>& texts) {
    for (std::size_t step = texts.size() - 1; step > 0; --step) {
      SCOPED_TRACE("Undo of step " + std::to_string(step));
      ASSERT_NE(texts[step], texts[step - 1]);
      triggerUndo();
      expectPane(texts[step - 1]);
    }
    for (std::size_t step = 1; step < texts.size(); ++step) {
      SCOPED_TRACE("Redo of step " + std::to_string(step));
      triggerRedo();
      expectPane(texts[step]);
    }
  }

  EditorApp app_;
  SelectTool selectTool_;
  TextEditor textEditor_;
  DocumentSyncController controller_;
};

TEST(UndoParityTests, CanvasDragThenSourceEditUndoesInReverseChronologicalOrder) {
  UndoParityHarness h;

  h.dragRectBy(25.0, 0.0);
  ASSERT_THAT(h.textEditor_.getText(), HasSubstr("translate(25)"));
  ASSERT_THAT(h.app_.document().sourceText(), Eq(h.textEditor_.getText()));

  h.replaceInSource("fill=\"blue\"", "fill=\"green\"");
  ASSERT_THAT(h.textEditor_.getText(), HasSubstr("fill=\"green\""));
  ASSERT_THAT(h.app_.document().sourceText(), Eq(h.textEditor_.getText()));

  // First undo reverts the source edit while keeping the canvas drag.
  h.textEditor_.undo();
  EXPECT_THAT(h.textEditor_.getText(), HasSubstr("fill=\"blue\""));
  EXPECT_THAT(h.textEditor_.getText(), HasSubstr("translate(25)"));
  EXPECT_THAT(h.app_.document().sourceText(), Eq(h.textEditor_.getText()));

  // Second undo reverts the canvas drag.
  h.textEditor_.undo();
  EXPECT_THAT(h.textEditor_.getText(), Not(HasSubstr("transform=")));
  EXPECT_THAT(h.app_.document().sourceText(), Eq(kParitySvg));

  // Two redos replay both in original chronological order.
  h.textEditor_.redo();
  EXPECT_THAT(h.textEditor_.getText(), HasSubstr("translate(25)"));
  EXPECT_THAT(h.textEditor_.getText(), HasSubstr("fill=\"blue\""));

  h.textEditor_.redo();
  EXPECT_THAT(h.textEditor_.getText(), HasSubstr("translate(25)"));
  EXPECT_THAT(h.textEditor_.getText(), HasSubstr("fill=\"green\""));
  EXPECT_THAT(h.app_.document().sourceText(), Eq(h.textEditor_.getText()));
}

TEST(UndoParityTests, SourceEditThenCanvasDragUndoesRegardlessOfFocusSurface) {
  UndoParityHarness h;

  h.replaceInSource("fill=\"red\"", "fill=\"orange\"");
  h.dragRectBy(15.0, 10.0);
  ASSERT_THAT(h.textEditor_.getText(), HasSubstr("fill=\"orange\""));
  ASSERT_THAT(h.textEditor_.getText(), HasSubstr("translate(15, 10)"));

  // Undo via canvas surface (app) first -> undoes the drag.
  h.triggerUndo();
  EXPECT_THAT(h.textEditor_.getText(), HasSubstr("fill=\"orange\""));
  EXPECT_THAT(h.textEditor_.getText(), Not(HasSubstr("transform=")));

  // Undo via source pane surface (textEditor) next -> undoes the source edit.
  h.textEditor_.undo();
  EXPECT_THAT(h.textEditor_.getText(), Eq(kParitySvg));
  EXPECT_THAT(h.app_.document().sourceText(), Eq(kParitySvg));

  // Redo via canvas surface -> restores source edit; redo via source surface -> restores drag.
  h.triggerRedo();
  EXPECT_THAT(h.textEditor_.getText(), HasSubstr("fill=\"orange\""));
  EXPECT_THAT(h.textEditor_.getText(), Not(HasSubstr("transform=")));

  h.textEditor_.redo();
  EXPECT_THAT(h.textEditor_.getText(), HasSubstr("fill=\"orange\""));
  EXPECT_THAT(h.textEditor_.getText(), HasSubstr("translate(15, 10)"));
}

TEST(UndoParityTests, BrokenSourceDraftUndoesToCleanSourceAndRedoesBackToDraft) {
  UndoParityHarness h;

  h.replaceInSource("fill=\"blue\"/>", "fill=\"blue\"");
  EXPECT_TRUE(h.app_.document().hasDrafts());

  h.textEditor_.undo();
  EXPECT_FALSE(h.app_.document().hasDrafts());
  EXPECT_THAT(h.textEditor_.getText(), Eq(kParitySvg));
  EXPECT_THAT(h.app_.document().sourceText(), Eq(kParitySvg));

  h.textEditor_.redo();
  EXPECT_TRUE(h.app_.document().hasDrafts());
  EXPECT_THAT(h.textEditor_.getText(),
              HasSubstr("<circle id=\"c1\" cx=\"120\" cy=\"120\" r=\"20\" fill=\"blue\"\n"));
}

TEST(UndoParityTests, EmacsNonDestructiveUndoChainWorksAcrossSourceAndCanvas) {
  UndoParityHarness h;

  h.dragRectBy(20.0, 0.0);
  h.replaceInSource("fill=\"blue\"", "fill=\"purple\"");

  h.triggerUndo();
  EXPECT_THAT(h.textEditor_.getText(), HasSubstr("fill=\"blue\""));

  // Breaking the undo chain makes the next undo reverse the previous undo itself.
  h.app_.undoTimeline().breakUndoChain();
  h.triggerUndo();
  EXPECT_THAT(h.textEditor_.getText(), HasSubstr("fill=\"purple\""));
}

TEST(UndoParityTests, ThrottledSourceEditFlushesChronologicallyBeforeUndo) {
  UndoParityHarness h;

  h.dragRectBy(10.0, 0.0);
  // First source edit starts the throttle window; second stays pending inside the window.
  h.replaceInSource("fill=\"blue\"", "fill=\"cyan\"", /*flushDebounce=*/false);
  h.replaceInSource("fill=\"cyan\"", "fill=\"magenta\"", /*flushDebounce=*/false);
  ASSERT_TRUE(h.controller_.hasPendingSourceTextSync());

  // Undo flushes the pending edit first so it undoes "magenta" -> "cyan", not the earlier drag.
  h.textEditor_.undo();
  EXPECT_THAT(h.textEditor_.getText(), HasSubstr("fill=\"cyan\""));
  EXPECT_THAT(h.textEditor_.getText(), HasSubstr("translate(10)"));
}

TEST(UndoParityTests, ShapeReleasedAwayFromTheLastDragFrameIsOneStep) {
  UndoParityHarness h;

  h.drawRectangle(Vector2d(50.0, 50.0), Vector2d(80.0, 80.0), Vector2d(90.0, 90.0));
  const std::string drawn = h.textEditor_.getText();
  ASSERT_THAT(drawn, HasSubstr("width=\"40\""));

  h.triggerUndo();
  h.expectPane(kParitySvg);
  h.triggerRedo();
  h.expectPane(drawn);
}

TEST(UndoParityTests, StepsBeforeADrawnShapeKeepTheirPositions) {
  // The shape goes in front of the circle, so undoing the circle's edit needs the shape's bytes to
  // be gone from the text and from the history's positions.
  constexpr std::string_view kSvg =
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="200" height="200">
  <g id="layer"><rect id="r1" x="10" y="10" width="30" height="30" fill="red"/></g>
  <circle id="c1" cx="120" cy="120" r="20" fill="blue"/>
</svg>)svg";
  UndoParityHarness h(kSvg);

  h.replaceInSource("fill=\"blue\"", "fill=\"green\"");
  const std::string recolored = h.textEditor_.getText();
  h.select("#r1");
  h.drawRectangle(Vector2d(50.0, 50.0), Vector2d(80.0, 80.0), Vector2d(90.0, 90.0));
  ASSERT_THAT(h.textEditor_.getText(), Ne(recolored));

  h.triggerUndo();
  h.expectPane(recolored);
  h.triggerUndo();
  h.expectPane(kSvg);
}

TEST(UndoParityTests, UndoOfADragInATagWithABrokenAttribute) {
  UndoParityHarness h;

  h.replaceInSource("x=\"10\"", "x=\"10");
  ASSERT_TRUE(h.app_.document().hasDrafts());
  const std::string broken = h.textEditor_.getText();
  h.dragRectBy(25.0, 0.0);
  ASSERT_THAT(h.textEditor_.getText(), HasSubstr("transform=\"translate(25)\""));

  h.triggerUndo();
  h.expectPane(broken);
  h.triggerUndo();
  h.expectPane(kParitySvg);
}

TEST(UndoParityTests, Issue3295_UndoAfterAnInsertionInFrontRestoresTheChangedElement) {
  constexpr std::string_view kSvg =
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100"><rect x="1" width="20" height="20" display="block" transform="translate(1)"/><rect x="40" width="20" height="20"/></svg>)svg";
  constexpr std::string_view kChangedRect = "<rect x=\"1\"";
  constexpr std::string_view kNewRect = "<rect x=\"70\" width=\"9\" height=\"9\"/>";
  for (const bool hide : {false, true}) {
    SCOPED_TRACE(hide ? "hide" : "drag");
    UndoParityHarness h(kSvg);
    const std::optional<svg::SVGElement> rect = h.app_.document().document().querySelector("rect");
    ASSERT_THAT(rect, Ne(std::nullopt));

    if (hide) {
      h.app_.setElementVisible(*rect, false);
      h.finishFrame();
    } else {
      h.dragFrom(Vector2d(10.0, 10.0), 10.0);
    }
    const std::string changed =
        hide ? Replaced(std::string(kSvg), "display=\"block\"", "display=\"none\"")
             : Replaced(std::string(kSvg), "translate(1)", "translate(11)");
    h.expectPane(changed);
    h.typeBefore(kChangedRect, kNewRect);
    h.pauseTyping();

    h.expectUndoAndRedoThrough({
        std::string(kSvg),
        changed,
        InsertedBefore(changed, kChangedRect, kNewRect),
    });
    EXPECT_THAT(h.app_.document().sourceText(), Eq(h.textEditor_.getText()));
    h.triggerUndo();
    h.triggerUndo();
    EXPECT_THAT(h.app_.document().sourceText(), Eq(kSvg));
    EXPECT_THAT(h.app_.document().document().querySelector("rect"), Eq(rect));
    EXPECT_THAT(rect->getAttribute("display"), Optional(Eq("block")));
    EXPECT_THAT(rect->getAttribute("transform"), Optional(Eq("translate(1)")));
  }
}

TEST(UndoParityTests, UndoPutsADeletedElementBackBehindTheBrokenTextInFrontOfIt) {
  constexpr std::string_view kSvg =
      R"svg(<svg xmlns="http://www.w3.org/2000/svg"><rect id="r1"/><circle id="c1" r="20"/></svg>)svg";
  UndoParityHarness h(kSvg);

  h.typeAt(kSvg.find("<circle"), "<x y");
  h.pauseTyping();
  ASSERT_TRUE(h.app_.document().hasDrafts());
  const std::string broken = h.textEditor_.getText();
  h.select("#c1");
  ASSERT_TRUE(h.app_.deleteSelectionWithUndo());
  h.finishFrame();
  ASSERT_THAT(h.textEditor_.getText(), Not(HasSubstr("<circle")));

  h.triggerUndo();
  h.expectPane(broken);
  h.triggerUndo();
  h.expectPane(kSvg);
}

TEST(UndoParityTests, UndoOfSendToBackAcrossBrokenText) {
  // The path is longer than the way it moves.
  constexpr std::string_view kSvg =
      R"svg(<svg xmlns="http://www.w3.org/2000/svg"><text id="t">abc</text><path id="p" d="M 0 0 L 100 100 L 200 100 L 300 0 L 100 5 L 100 7 Z"/></svg>)svg";
  UndoParityHarness h(kSvg);

  h.replaceInSource("abc", "ab<c");
  ASSERT_TRUE(h.app_.document().hasDrafts());
  const std::string broken = h.textEditor_.getText();
  h.select("#p");
  ASSERT_TRUE(h.app_.reorderSelectedElement(EditorApp::ZOrder::SendToBack));
  h.finishFrame();
  ASSERT_LT(h.textEditor_.getText().find("<path"), h.textEditor_.getText().find("<text"));

  h.triggerUndo();
  h.expectPane(broken);
  h.triggerUndo();
  h.expectPane(kSvg);
}

TEST(UndoParityTests, DeletingElementsOnBothSidesOfBrokenTextIsOneStep) {
  constexpr std::string_view kSvg =
      R"svg(<svg xmlns="http://www.w3.org/2000/svg">
  <rect id="r1"/>
  <text id="t">abc</text>
  <circle id="c1" r="20"/>
</svg>)svg";
  UndoParityHarness h(kSvg);

  h.replaceInSource("abc", "ab<c");
  ASSERT_TRUE(h.app_.document().hasDrafts());
  const std::string broken = h.textEditor_.getText();
  svg::SVGDocument& document = h.app_.document().document();
  const std::optional<svg::SVGElement> rect = document.querySelector("#r1");
  const std::optional<svg::SVGElement> circle = document.querySelector("#c1");
  ASSERT_TRUE(rect.has_value() && circle.has_value());
  h.app_.setSelection(std::vector<svg::SVGElement>{*rect, *circle});
  ASSERT_TRUE(h.app_.deleteSelectionWithUndo());
  h.finishFrame();
  const std::string deleted = h.textEditor_.getText();
  ASSERT_THAT(deleted, Not(HasSubstr("<circle")));

  h.triggerUndo();
  h.expectPane(broken);
  h.triggerRedo();
  h.expectPane(deleted);
  h.triggerUndo();
  h.triggerUndo();
  h.expectPane(kSvg);
}

TEST(UndoParityTests, CanvasEditKeepsTextThatWaitsForAPauseWhileOtherTextIsBroken) {
  UndoParityHarness h;

  h.replaceInSource("fill=\"blue\"", "fill=\"blue");
  ASSERT_TRUE(h.app_.document().hasDrafts());
  h.typeAt(h.textEditor_.getText().find("red"), "dark");
  h.typeAt(h.textEditor_.getText().find("30\" fill"), "7");
  ASSERT_TRUE(h.controller_.hasPendingSourceTextSync());

  const std::optional<svg::SVGElement> circle = h.app_.document().document().querySelector("#c1");
  ASSERT_THAT(circle, Ne(std::nullopt));
  h.app_.applyMutation(EditorCommand::SetAttributeCommand(*circle, "r", "25"));
  h.finishFrame();
  h.pauseTyping();

  h.expectPane(R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="200" height="200">
  <rect id="r1" x="10" y="10" width="30" height="730" fill="darkred"/>
  <circle id="c1" cx="120" cy="120" r="25" fill="blue/>
</svg>)svg");
}

TEST(UndoParityTests, UndoOfADragThatStartedWhileTextWaitedForAPause) {
  UndoParityHarness h;

  h.typeAt(h.textEditor_.getText().find("  <rect"), "<!--a");
  h.typeAt(h.textEditor_.getText().find("  <rect"), "bc-->");
  ASSERT_TRUE(h.controller_.hasPendingSourceTextSync());
  h.selectTool_.onMouseDown(h.app_, Vector2d(20.0, 20.0), MouseModifiers{});
  h.selectTool_.onMouseMove(h.app_, Vector2d(30.0, 20.0), /*buttonHeld=*/true);
  h.finishFrame();
  h.pauseTyping();
  const std::string typed = h.textEditor_.getText();
  ASSERT_THAT(typed, HasSubstr("<!--abc-->"));
  h.selectTool_.onMouseMove(h.app_, Vector2d(45.0, 20.0), /*buttonHeld=*/true);
  h.finishFrame();
  h.selectTool_.onMouseUp(h.app_, Vector2d(45.0, 20.0));
  h.finishFrame();
  ASSERT_THAT(h.textEditor_.getText(), HasSubstr("transform=\"translate(25)\""));

  h.triggerUndo();
  h.expectPane(typed);
}

TEST(UndoParityTests, UndoRemovesPastedTextOverALimitAndRedoBringsItBack) {
  UndoParityHarness h;

  h.dragRectBy(25.0, 0.0);
  const std::string moved = h.textEditor_.getText();
  std::string tooDeep;
  for (int i = 0; i < 400; ++i) {
    tooDeep += "<g>";
  }
  for (int i = 0; i < 400; ++i) {
    tooDeep += "</g>";
  }
  h.typeAt(moved.find("  <circle"), tooDeep);
  h.pauseTyping();
  ASSERT_TRUE(h.app_.document().hasLimitError());
  const std::string pasted = h.textEditor_.getText();

  h.triggerUndo();
  h.expectPane(moved);
  EXPECT_FALSE(h.app_.document().hasLimitError());
  h.triggerUndo();
  h.expectPane(kParitySvg);
  h.triggerRedo();
  h.triggerRedo();
  h.expectPane(pasted);
}

TEST(UndoParityTests, StepsBetweenBrokenTextsUndoAndRedoToEachEarlierText) {
  // The group keeps an element when "#r" is deleted. The editor also deletes a group without
  // elements, which it must refuse here because the group contains broken text.
  constexpr std::string_view kSvg =
      R"svg(<svg xmlns="http://www.w3.org/2000/svg"><path id="p1"/>)svg"
      R"svg(<g><circle/>ab<rect id="r" x="1"/>cd</g><path id="p2"/></svg>)svg";
  UndoParityHarness h(kSvg);
  std::vector<std::string> texts{h.textEditor_.getText()};
  const auto type = [&](std::string_view needle, std::string_view replacement) {
    h.replaceInSource(needle, replacement);
    texts.push_back(h.textEditor_.getText());
  };
  const auto remove = [&](std::string_view selector) {
    h.select(selector);
    ASSERT_TRUE(h.app_.deleteSelectionWithUndo());
    h.finishFrame();
    texts.push_back(h.textEditor_.getText());
  };

  // Canvas steps are between the typed ones, so that no two typed ones become one step.
  type("ab", "a<b");
  remove("#p1");
  type("cd", "c<d");
  remove("#p2");
  type("x=\"1\"", "x=\"20\"");
  ASSERT_TRUE(h.app_.document().hasDrafts());
  remove("#r");

  h.expectUndoAndRedo(texts);
}

TEST(UndoParityTests, MixedStepsUndoAndRedoToEachEarlierText) {
  UndoParityHarness h;
  std::vector<std::string> texts{h.textEditor_.getText()};

  h.dragRectBy(25.0, 0.0);
  texts.push_back(h.textEditor_.getText());
  h.replaceInSource("fill=\"blue\"/>", "fill=\"blue\"");
  ASSERT_TRUE(h.app_.document().hasDrafts());
  texts.push_back(h.textEditor_.getText());
  h.dragRectBy(15.0, 10.0);
  texts.push_back(h.textEditor_.getText());
  h.replaceInSource("fill=\"blue\"", "fill=\"blue\"/>");
  ASSERT_FALSE(h.app_.document().hasDrafts());
  texts.push_back(h.textEditor_.getText());
  h.select("#c1");
  ASSERT_TRUE(h.app_.deleteSelectionWithUndo());
  h.finishFrame();
  texts.push_back(h.textEditor_.getText());

  h.expectUndoAndRedo(texts);
}

TEST(UndoParityTests, TextTypedDuringARenderIsKeptBesideBrokenText) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Reading from two threads needs a build with threading";
  }
  UndoParityHarness h;
  const std::string broken = InsertedBefore(std::string(kParitySvg), "<circle", "<x y");
  h.typeBefore("<circle", "<x y");
  h.pauseTyping();
  ASSERT_TRUE(h.app_.document().hasDrafts());
  h.expectPane(broken);
  const std::string source(h.app_.document().sourceText());

  tests::HeldDocumentAccess render(h.app_.document().document());
  render.letEnd();
  h.typeBefore("<circle", "z");
  h.pauseTypingDuringRender();
  render.release();
  h.pauseTyping();

  EXPECT_TRUE(h.app_.document().hasDrafts());
  EXPECT_THAT(h.app_.document().sourceText(), Eq(source));
  h.expectUndoAndRedoThrough({
      std::string(kParitySvg),
      broken,
      InsertedBefore(std::string(kParitySvg), "<circle", "<x yz"),
  });
  EXPECT_TRUE(h.app_.document().hasDrafts());
}

TEST(UndoParityTests, DragAfterTextTypedDuringARenderKeepsTheText) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Reading from two threads needs a build with threading";
  }
  UndoParityHarness h;
  const std::string broken = InsertedBefore(std::string(kParitySvg), "<circle", "<x y");
  const std::string typed = InsertedBefore(std::string(kParitySvg), "<circle", "<x yz");
  h.typeBefore("<circle", "<x y");
  h.pauseTyping();
  ASSERT_TRUE(h.app_.document().hasDrafts());

  tests::HeldDocumentAccess render(h.app_.document().document());
  render.letEnd();
  h.typeBefore("<circle", "z");
  h.pauseTypingDuringRender();
  render.release();
  h.dragFrom(Vector2d(20.0, 20.0), 25.0);

  h.expectUndoAndRedoThrough({
      std::string(kParitySvg),
      broken,
      typed,
      Replaced(typed, "fill=\"red\"", "fill=\"red\" transform=\"translate(25)\""),
  });
}

TEST(UndoParityTests, DeletingAnElementThatContainsTextOverALimitIsRefused) {
  constexpr std::string_view kSvg =
      R"svg(<svg xmlns="http://www.w3.org/2000/svg"><g id="a"><rect id="r1"/></g><circle id="c1" r="20"/></svg>)svg";
  UndoParityHarness h(kSvg);
  const std::string pasted = InsertedBefore(std::string(kSvg), "</g>", TooDeepElements());
  h.typeBefore("</g>", TooDeepElements());
  h.pauseTyping();
  ASSERT_TRUE(h.app_.document().hasLimitError());
  h.expectPane(pasted);

  h.select("#a");
  (void)h.app_.deleteSelectionWithUndo();
  h.finishFrame();

  EXPECT_THAT(h.app_.document().document().querySelector("#a"), Ne(std::nullopt));
  EXPECT_THAT(h.app_.document().sourceText(), Eq(kSvg));
  EXPECT_TRUE(h.app_.document().hasLimitError());
  h.expectUndoAndRedoThrough({std::string(kSvg), pasted});
  EXPECT_TRUE(h.app_.document().hasLimitError());
}

/// A paste that the document refuses.
struct RefusedPaste {
  std::string_view name;
  std::string text;
};

/// Maximum size of the text in the tests with a \ref RefusedPaste.
constexpr std::size_t kSmallMaximumSize = 8192;

/// One paste for each kind of limit. Both have spaces, so they are steps of their own.
std::vector<RefusedPaste> RefusedPastes() {
  return {
      {"too deep", TooDeepElements()},
      {"too large", std::string(kSmallMaximumSize, ' ')},
  };
}

/// Open the document of \p h again, with \ref kSmallMaximumSize as its limit.
void LimitSourceSize(UndoParityHarness& h) {
  svg::source::SourceView::Options options;
  options.maximumSourceSize = kSmallMaximumSize;
  ParseWarningSink sink = ParseWarningSink::Disabled();
  auto view = svg::source::SourceView::Open(kParitySvg, sink, options);
  ASSERT_TRUE(view.hasResult());
  h.app_.document().setDocument(std::move(view.result()));
}

/// Type an opening tag in front of the rectangle, which stays a draft, and paste \p text directly
/// behind it. The document refuses the paste, whose draft then contains the tag too.
void PasteBehindBrokenText(UndoParityHarness& h, std::string_view text) {
  h.typeBefore("<rect", "<g>");
  h.pauseTyping();
  ASSERT_TRUE(h.app_.document().hasDrafts());
  ASSERT_FALSE(h.app_.document().hasLimitError());
  h.typeBefore("<rect", text);
  h.pauseTyping();
  ASSERT_TRUE(h.app_.document().hasLimitError());
  ASSERT_TRUE(h.controller_.hasRefusedSourceText());
}

/// Expect that the document has \p broken with its error, and that a drag of the circle keeps it.
void ExpectBrokenTextSurvivesADrag(UndoParityHarness& h, const std::string& broken) {
  h.expectPane(broken);
  EXPECT_TRUE(h.app_.document().hasDrafts());
  EXPECT_FALSE(h.app_.document().hasLimitError());
  EXPECT_FALSE(h.controller_.hasRefusedSourceText());
  h.controller_.syncParseErrorMarkers(h.app_, h.textEditor_);
  EXPECT_THAT(h.controller_.sourceDiagnostics().diagnostics, Not(IsEmpty()));

  h.dragFrom(Vector2d(120.0, 120.0), 25.0);

  h.expectPane(Replaced(broken, "fill=\"blue\"", "fill=\"blue\" transform=\"translate(25)\""));
  EXPECT_TRUE(h.app_.document().hasDrafts());
}

TEST(UndoParityTests, DeletingARefusedPasteKeepsTheBrokenTextInFrontOfIt) {
  const std::string broken = InsertedBefore(std::string(kParitySvg), "<rect", "<g>");
  for (const RefusedPaste& paste : RefusedPastes()) {
    SCOPED_TRACE(paste.name);
    UndoParityHarness h;
    ASSERT_NO_FATAL_FAILURE(LimitSourceSize(h));
    ASSERT_NO_FATAL_FAILURE(PasteBehindBrokenText(h, paste.text));

    h.replaceInSource(paste.text, "");

    h.expectUndoAndRedoThrough({
        std::string(kParitySvg),
        broken,
        InsertedBefore(broken, "<rect", paste.text),
        broken,
    });
    ExpectBrokenTextSurvivesADrag(h, broken);
  }
}

TEST(UndoParityTests, UndoOfARefusedPasteKeepsTheBrokenTextInFrontOfIt) {
  const std::string broken = InsertedBefore(std::string(kParitySvg), "<rect", "<g>");
  for (const RefusedPaste& paste : RefusedPastes()) {
    SCOPED_TRACE(paste.name);
    UndoParityHarness h;
    ASSERT_NO_FATAL_FAILURE(LimitSourceSize(h));
    ASSERT_NO_FATAL_FAILURE(PasteBehindBrokenText(h, paste.text));

    h.triggerUndo();
    h.expectPane(broken);
    h.triggerRedo();
    h.expectPane(InsertedBefore(broken, "<rect", paste.text));
    EXPECT_TRUE(h.app_.document().hasLimitError());
    h.triggerUndo();

    ExpectBrokenTextSurvivesADrag(h, broken);
  }
}

// After the drag, the editor compares the pane with the text that the document accepted. That is
// not the text of the document's pane, which has the first draft too.
TEST(UndoParityTests, TypingTheAcceptedTextOverARefusedPasteDropsAllBrokenText) {
  UndoParityHarness h;
  const std::string moved = Replaced(std::string(kParitySvg), "fill=\"blue\"",
                                     "fill=\"blue\" transform=\"translate(25)\"");
  h.typeBefore("<rect", "<x y");
  h.pauseTyping();
  h.typeBefore("</svg>", TooDeepElements());
  h.pauseTyping();
  ASSERT_TRUE(h.controller_.hasRefusedSourceText());
  h.dragFrom(Vector2d(120.0, 120.0), 25.0);
  ASSERT_THAT(h.app_.document().sourceText(), Eq(moved));

  h.replaceInSource(h.textEditor_.getText(), moved);

  h.expectPane(moved);
  EXPECT_FALSE(h.app_.document().hasDrafts());
  EXPECT_FALSE(h.controller_.hasRefusedSourceText());
}

TEST(UndoParityTests, UndoKeepsTextThatTheDocumentCouldNotTake) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Reading from two threads needs a build with threading";
  }
  UndoParityHarness h;
  h.dragRectBy(25.0, 0.0);
  const std::string moved = h.textEditor_.getText();
  h.app_.setSelection(std::nullopt);
  svg::SVGDocument& document = h.app_.document().document();
  {
    // This thread reads the document beside another one, so an edit cannot wait and is refused.
    const tests::HeldDocumentAccess render(document);
    const svg::DocumentReadAccess access = document.readAccess();
    h.typeBefore("blue", "dark");
  }
  ASSERT_THAT(h.textEditor_.getText(), Eq(InsertedBefore(moved, "blue", "dark")));
  ASSERT_THAT(h.app_.document().paneText(), Eq(moved));

  h.triggerUndo();
  EXPECT_THAT(h.textEditor_.getText(), Eq(InsertedBefore(std::string(kParitySvg), "blue", "dark")));
  h.pauseTyping();

  h.expectPane(InsertedBefore(std::string(kParitySvg), "blue", "dark"));
  EXPECT_FALSE(h.app_.document().hasDrafts());
}

TEST(UndoParityTests, DragBetweenTwoPastesOverALimitKeepsBoth) {
  UndoParityHarness h;
  const std::string first = InsertedBefore(std::string(kParitySvg), "  <rect", TooDeepElements());
  const std::string second = InsertedBefore(first, "</svg>", TooDeepElements());
  h.typeBefore("  <rect", TooDeepElements());
  h.pauseTyping();
  h.expectPane(first);
  h.typeBefore("</svg>", TooDeepElements());
  h.pauseTyping();
  h.expectPane(second);
  ASSERT_TRUE(h.app_.document().hasLimitError());

  h.dragFrom(Vector2d(20.0, 20.0), 25.0);

  // The editor can apply the drag, or refuse it when both pastes and the text between them are one
  // draft. The pastes stay either way.
  EXPECT_TRUE(h.app_.document().hasLimitError());
  std::vector<std::string> texts{std::string(kParitySvg), first, second};
  if (h.app_.document().sourceText() != kParitySvg) {
    texts.push_back(Replaced(second, "fill=\"red\"", "fill=\"red\" transform=\"translate(25)\""));
  }
  h.expectUndoAndRedoThrough(texts);
  EXPECT_TRUE(h.app_.document().hasLimitError());
}

TEST(UndoParityTests, TwoDragsBetweenBrokenTextAndTextOverALimitKeepBoth) {
  constexpr std::string_view kSvg =
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="200" height="200">
  <line id="l1" x1="1"/>
  <rect id="r1" x="10" y="10" width="30" height="30" fill="red"/>
</svg>)svg";
  UndoParityHarness h(kSvg);
  const std::string broken = InsertedBefore(std::string(kSvg), "<line", "<x y");
  const std::string pasted = InsertedBefore(broken, "</svg>", TooDeepElements());
  const std::string movedOnce =
      Replaced(pasted, "fill=\"red\"", "fill=\"red\" transform=\"translate(25)\"");
  const std::string movedTwice = Replaced(movedOnce, "translate(25)", "translate(40)");
  h.typeBefore("<line", "<x y");
  h.pauseTyping();
  ASSERT_TRUE(h.app_.document().hasDrafts());
  h.typeBefore("</svg>", TooDeepElements());
  h.pauseTyping();
  ASSERT_TRUE(h.app_.document().hasLimitError());

  h.dragFrom(Vector2d(20.0, 20.0), 25.0);
  h.expectPane(movedOnce);
  h.dragFrom(Vector2d(45.0, 20.0), 15.0);

  EXPECT_TRUE(h.app_.document().hasDrafts());
  EXPECT_TRUE(h.app_.document().hasLimitError());
  h.expectUndoAndRedoThrough({std::string(kSvg), broken, pasted, movedOnce, movedTwice});
  EXPECT_TRUE(h.app_.document().hasLimitError());
}

TEST(UndoParityTests, TextTypedDuringARenderKeepsAReleasedDrag) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Reading from two threads needs a build with threading";
  }
  UndoParityHarness h;
  const std::string moved =
      Replaced(std::string(kParitySvg), "fill=\"red\"", "fill=\"red\" transform=\"translate(25)\"");
  const std::string both = InsertedBefore(moved, "blue", "dark");
  h.selectTool_.onMouseDown(h.app_, Vector2d(20.0, 20.0), MouseModifiers{});
  h.selectTool_.onMouseMove(h.app_, Vector2d(45.0, 20.0), /*buttonHeld=*/true);
  h.finishFrame();
  h.selectTool_.onMouseUp(h.app_, Vector2d(45.0, 20.0));

  // The end of the drag still waits for a frame when the text is typed.
  tests::HeldDocumentAccess render(h.app_.document().document());
  render.letEnd();
  h.typeBefore("blue", "dark");
  h.pauseTypingDuringRender();
  render.release();
  h.pauseTyping();

  EXPECT_THAT(h.app_.document().sourceText(), Eq(both));
  EXPECT_FALSE(h.app_.document().hasDrafts());
  h.expectUndoAndRedoThrough({std::string(kParitySvg), moved, both});
  EXPECT_THAT(h.app_.document().sourceText(), Eq(both));
}

TEST(UndoParityTests, TextTypedDuringARenderKeepsAReleasedDragOfTwoShapes) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Reading from two threads needs a build with threading";
  }
  UndoParityHarness h;
  const std::string moved = Replaced(
      Replaced(std::string(kParitySvg), "fill=\"red\"", "fill=\"red\" transform=\"translate(25)\""),
      "fill=\"blue\"", "fill=\"blue\" transform=\"translate(25)\"");
  const std::string both = InsertedBefore(moved, "blue", "dark");
  const std::optional<svg::SVGElement> rect = h.app_.document().document().querySelector("#r1");
  const std::optional<svg::SVGElement> circle = h.app_.document().document().querySelector("#c1");
  ASSERT_THAT(rect, Ne(std::nullopt));
  ASSERT_THAT(circle, Ne(std::nullopt));
  h.app_.setSelection(std::vector<svg::SVGElement>{*circle, *rect});

  // The drag starts on the circle, so its attribute is written first. The one of the rectangle is
  // written second, and moves the text of the circle.
  h.selectTool_.onMouseDown(h.app_, Vector2d(120.0, 120.0), MouseModifiers{});
  h.selectTool_.onMouseMove(h.app_, Vector2d(145.0, 120.0), /*buttonHeld=*/true);
  h.finishFrame();
  h.selectTool_.onMouseUp(h.app_, Vector2d(145.0, 120.0));

  tests::HeldDocumentAccess render(h.app_.document().document());
  render.letEnd();
  h.typeBefore("blue", "dark");
  h.pauseTypingDuringRender();
  render.release();
  h.pauseTyping();

  EXPECT_THAT(h.app_.document().sourceText(), Eq(both));
  h.expectUndoAndRedoThrough({std::string(kParitySvg), moved, both});
}

TEST(UndoParityTests, TypedTextThatConflictsWithOneShapeOfADragKeepsTheOtherShape) {
  UndoParityHarness h;
  const std::optional<svg::SVGElement> rect = h.app_.document().document().querySelector("#r1");
  const std::optional<svg::SVGElement> circle = h.app_.document().document().querySelector("#c1");
  ASSERT_THAT(rect, Ne(std::nullopt));
  ASSERT_THAT(circle, Ne(std::nullopt));
  h.app_.applyMutation(EditorCommand::SetAttributeCommand(*circle, "fill", "green"));
  h.app_.applyMutation(EditorCommand::SetAttributeCommand(*rect, "x", "35"));

  h.typeBefore("lue\"", "right b");
  h.pauseTyping();

  h.expectPane(
      Replaced(Replaced(std::string(kParitySvg), "x=\"10\"", "x=\"35\""), "blue", "bright blue"));
}

constexpr std::string_view kStructureSvg =
    R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="200" height="200">
  <g>
    <rect id="r1" x="10" y="10" width="30" height="30" fill="red"/>
    <line id="l1" x2="9" stroke="black"/>
  </g>
  <circle id="c1" cx="120" cy="120" r="20" fill="blue"/>
  <use id="u1" href="#c1" x="5"/>
</svg>)svg";

/// A canvas edit that changes several places of the source, and text typed in one of them.
struct StructureEdit {
  std::string_view name;
  std::vector<std::string_view> selected;
  std::function<bool(EditorApp&)> queue;
  /// The text is typed in front of this.
  std::string_view typedBefore;
  /// Whether the edit has one command only. The pane then keeps none of its changes.
  bool oneCommand = false;
};

std::vector<StructureEdit> StructureEdits() {
  return {
      {"move in the paint order",
       {"#c1"},
       [](EditorApp& app) { return app.reorderSelectedElement(EditorApp::ZOrder::BringToFront); },
       "blue",
       /*oneCommand=*/true},
      {"move to another parent",
       {"#c1"},
       [](EditorApp& app) {
         const std::optional<svg::SVGElement> group = app.document().document().querySelector("g");
         return group.has_value() &&
                app.moveElementBefore(app.selectedElements().front(), *group, std::nullopt);
       },
       "blue",
       /*oneCommand=*/true},
      {"group", {"#c1", "#u1"}, [](EditorApp& app) { return app.groupSelection(); }, "blue"},
      {"ungroup", {"g"}, [](EditorApp& app) { return app.ungroupSelection(); }, "red"},
      {"rename",
       {"#c1"},
       [](EditorApp& app) { return app.renameSelectedElement("renamed"); },
       "c1\" cx"},
  };
}

/// How often \p text has \p needle.
std::size_t CountOf(std::string_view text, std::string_view needle) {
  std::size_t count = 0;
  for (std::size_t at = text.find(needle); at != std::string_view::npos;
       at = text.find(needle, at + needle.size())) {
    ++count;
  }
  return count;
}

/// Select the elements of \p edit and queue its commands.
void QueueStructureEdit(UndoParityHarness& h, const StructureEdit& edit) {
  std::vector<svg::SVGElement> elements;
  for (const std::string_view selector : edit.selected) {
    const std::optional<svg::SVGElement> element =
        h.app_.document().document().querySelector(selector);
    ASSERT_THAT(element, Ne(std::nullopt)) << selector;
    elements.push_back(*element);
  }
  h.app_.setSelection(elements);
  ASSERT_TRUE(edit.queue(h.app_));
}

// The command removes the element at one place and inserts it at another one. The typed text is in
// the way of the first change only.
TEST(UndoParityTests, TypedTextThatConflictsWithAMoveLeavesNoSecondElement) {
  const std::string typedText = "dark";
  for (const StructureEdit& edit : StructureEdits()) {
    SCOPED_TRACE(edit.name);
    UndoParityHarness inTurn(kStructureSvg);
    ASSERT_NO_FATAL_FAILURE(QueueStructureEdit(inTurn, edit));
    inTurn.finishFrame();
    const std::string edited = inTurn.textEditor_.getText();
    ASSERT_THAT(edited, Ne(kStructureSvg));

    UndoParityHarness h(kStructureSvg);
    ASSERT_NO_FATAL_FAILURE(QueueStructureEdit(h, edit));
    h.typeBefore(edit.typedBefore, typedText);
    h.pauseTyping();

    const std::string both = h.textEditor_.getText();
    for (const std::string_view needle : {"<rect", "<line", "<circle", "<use", "dark"}) {
      EXPECT_THAT(CountOf(both, needle), Eq(1u)) << needle << " in " << both;
    }
    if (edit.oneCommand) {
      EXPECT_THAT(both,
                  Eq(InsertedBefore(std::string(kStructureSvg), edit.typedBefore, typedText)));
    }
    EXPECT_FALSE(h.app_.document().hasDrafts());

    // The first undo gives the canvas edit without the typed text.
    h.expectUndoAndRedoThrough({std::string(kStructureSvg), edited, both});
  }
}

/// Make more canvas edits than the document keeps for the source pane.
///
/// @return \p text with these edits.
std::string MakeTooManyCanvasEdits(UndoParityHarness& h, std::string text) {
  const std::optional<svg::SVGElement> rect = h.app_.document().document().querySelector("#r1");
  const std::optional<svg::SVGElement> circle = h.app_.document().document().querySelector("#c1");
  EXPECT_THAT(rect, Ne(std::nullopt));
  EXPECT_THAT(circle, Ne(std::nullopt));
  if (!rect.has_value() || !circle.has_value()) {
    return text;
  }
  for (std::size_t i = 0; i <= AsyncSVGDocument::kMaxUnmirroredSourceDeltas; ++i) {
    h.app_.applyMutation(
        EditorCommand::SetAttributeCommand(*rect, "width", i % 2 == 0 ? "44" : "55"));
    EXPECT_TRUE(h.app_.flushFrame());
  }
  h.app_.applyMutation(EditorCommand::SetAttributeCommand(*rect, "width", "666"));
  h.app_.applyMutation(EditorCommand::SetAttributeCommand(*circle, "r", "7"));
  EXPECT_TRUE(h.app_.flushFrame());
  return Replaced(Replaced(std::move(text), "width=\"30\"", "width=\"666\""), "r=\"20\"",
                  "r=\"7\"");
}

TEST(UndoParityTests, TextTypedAfterTooManyCanvasEditsIsKept) {
  UndoParityHarness h;
  const std::string edited = MakeTooManyCanvasEdits(h, std::string(kParitySvg));

  h.typeBefore("<circle", "<!--typed-->");
  h.pauseTyping();

  h.expectPane(InsertedBefore(edited, "<circle", "<!--typed-->"));
  h.triggerUndo();
  h.expectPane(edited);
}

TEST(UndoParityTests, TextThatWaitsForAPauseIsKeptAfterTooManyCanvasEdits) {
  UndoParityHarness h;
  h.typeBefore("<circle", "<!--a-->");
  h.typeBefore("<circle", "<!--b-->");
  ASSERT_TRUE(h.controller_.hasPendingSourceTextSync());
  const std::string expected = MakeTooManyCanvasEdits(
      h, InsertedBefore(std::string(kParitySvg), "<circle", "<!--a--><!--b-->"));

  h.finishFrame();
  EXPECT_THAT(h.textEditor_.getText(), Eq(expected));
  const std::size_t cursor =
      h.textEditor_.getByteOffsetAtCoordinates(h.textEditor_.getCursorPosition());
  EXPECT_THAT(cursor, Eq(expected.find("<circle"))) << "the next key goes to another place";
  h.pauseTyping();

  h.expectPane(expected);
}

TEST(UndoParityTests, TextThatWaitsForAPauseIsKeptByAnUndo) {
  UndoParityHarness h;
  h.typeBefore("<circle", "<!--a-->");
  h.app_.undo();
  h.typeBefore("<rect", "<!--b-->");
  ASSERT_TRUE(h.controller_.hasPendingSourceTextSync());

  h.finishFrame();
  h.pauseTyping();

  h.expectPane(InsertedBefore(std::string(kParitySvg), "<rect", "<!--b-->"));
}

TEST(UndoParityTests, TextTypedJustBeforeAWritebackReachesTheDocument) {
  UndoParityHarness h;
  const std::optional<svg::SVGElement> rect = h.app_.document().document().querySelector("#r1");
  ASSERT_THAT(rect, Ne(std::nullopt));
  h.app_.applyMutation(EditorCommand::SetAttributeCommand(*rect, "x", "35"));
  h.textEditor_.setCursorPosition(
      h.textEditor_.getCoordinatesAtByteOffset(kParitySvg.find("<circle")));
  h.textEditor_.insertText("<!--typed-->");

  h.finishFrame();
  h.pauseTyping();

  h.expectPane(InsertedBefore(Replaced(std::string(kParitySvg), "x=\"10\"", "x=\"35\""), "<circle",
                              "<!--typed-->"));
}

TEST(UndoParityTests, TextTypedDuringRendersEditsTheOpenDocument) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Reading from two threads needs a build with threading";
  }
  UndoParityHarness h;
  const std::optional<svg::SVGElement> rect = h.app_.document().document().querySelector("#r1");
  ASSERT_THAT(rect, Ne(std::nullopt));
  const std::uint64_t generation = h.app_.document().documentGeneration();
  std::vector<std::string> texts{std::string(kParitySvg)};

  for (const std::string_view key : {"d", "a", "r", "k"}) {
    tests::HeldDocumentAccess render(h.app_.document().document());
    render.letEnd();
    h.typeBefore("blue", key);
    h.pauseTypingDuringRender();
    render.release();
    h.pauseTyping();
    texts.push_back(InsertedBefore(texts.back(), "blue", key));
    h.expectPane(texts.back());
  }

  EXPECT_THAT(h.app_.document().sourceText(), Eq(texts.back()));
  EXPECT_THAT(h.app_.document().documentGeneration(), Eq(generation))
      << "the whole document was read again";
  EXPECT_THAT(h.app_.document().document().querySelector("#r1"), Eq(rect));
  h.expectUndoAndRedoWithin(texts);
}

TEST(UndoParityTests, PasteOverALimitAndAKeyDuringOneRenderAreTwoSteps) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Reading from two threads needs a build with threading";
  }
  UndoParityHarness h;
  const std::string pasted =
      InsertedBefore(std::string(kParitySvg), "  <circle", TooDeepElements());

  tests::HeldDocumentAccess render(h.app_.document().document());
  render.letEnd();
  h.typeBefore("  <circle", TooDeepElements());
  h.pauseTypingDuringRender();
  h.typeBefore("red", "dark");
  h.pauseTypingDuringRender();
  render.release();
  h.pauseTyping();

  EXPECT_TRUE(h.app_.document().hasLimitError());
  h.expectUndoAndRedoThrough({
      std::string(kParitySvg),
      pasted,
      InsertedBefore(pasted, "red", "dark"),
  });
  EXPECT_TRUE(h.app_.document().hasLimitError());
}

TEST(UndoParityTests, PasteOverALimitAndItsRemovalDuringOneRenderAreTwoSteps) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Reading from two threads needs a build with threading";
  }
  UndoParityHarness h;
  const std::string tooDeep = TooDeepElements();
  const std::string pasted = InsertedBefore(std::string(kParitySvg), "  <circle", tooDeep);

  tests::HeldDocumentAccess render(h.app_.document().document());
  render.letEnd();
  h.typeBefore("  <circle", tooDeep);
  h.pauseTypingDuringRender();
  const std::size_t start = pasted.find(tooDeep);
  h.textEditor_.setSelection(h.textEditor_.getCoordinatesAtByteOffset(start),
                             h.textEditor_.getCoordinatesAtByteOffset(start + tooDeep.size()));
  h.textEditor_.insertText("");
  EXPECT_THAT(h.textEditor_.getText(), Eq(kParitySvg));
  h.controller_.handleTextEdits(h.app_, h.textEditor_, /*deltaSeconds=*/0.0f);
  h.pauseTypingDuringRender();
  render.release();
  h.pauseTyping();

  EXPECT_FALSE(h.app_.document().hasLimitError());
  EXPECT_FALSE(h.app_.document().hasDrafts());
  EXPECT_THAT(h.app_.document().sourceText(), Eq(kParitySvg));
  h.expectUndoAndRedoThrough({std::string(kParitySvg), pasted, std::string(kParitySvg)});
}

TEST(UndoParityTests, EditOnAReadingThreadNeedsToBeTheOnlyReader) {
  if (!kThreadingEnabled) {
    GTEST_SKIP() << "Reading from two threads needs a build with threading";
  }
  const std::string edited = InsertedBefore(std::string(kParitySvg), "blue", "dark");
  const std::size_t offset = kParitySvg.find("blue");
  const svg::source::SourceEdit edit{.start = offset, .end = offset, .replacement = "dark"};
  UndoParityHarness h;
  svg::SVGDocument& document = h.app_.document().document();
  std::optional<tests::HeldDocumentAccess> render;
  render.emplace(document);
  {
    const svg::DocumentReadAccess access = document.readAccess();
    // Waiting for write access would never end here, because this thread itself holds read access.
    const svg::source::SourceEditResult refused = h.app_.document().sourceView().applyEdit(edit);
    EXPECT_TRUE(refused.refused);
    EXPECT_FALSE(refused.accepted);
    EXPECT_THAT(refused.failureReason,
                Eq(svg::source::SourceEditFailureReason::LockedByCurrentThreadReader));
    ASSERT_THAT(refused.diagnostic, Ne(std::nullopt));
    EXPECT_THAT(std::string_view(refused.diagnostic->reason), Ne(""));
    EXPECT_THAT(h.app_.document().sourceText(), Eq(kParitySvg));
    h.expectPane(kParitySvg);
    EXPECT_FALSE(h.app_.document().hasDrafts());

    render.reset();

    // The refusal leaves nothing behind that stops the same edit when no other thread reads.
    const svg::source::SourceEditResult accepted = h.app_.document().sourceView().applyEdit(edit);
    EXPECT_TRUE(accepted.accepted);
    EXPECT_FALSE(accepted.refused);
    EXPECT_THAT(h.app_.document().sourceText(), Eq(edited));
    EXPECT_FALSE(h.app_.document().hasDrafts());
  }
  // The thread still has the access that it had before the edit, and gives it back.
  EXPECT_TRUE(document.tryWriteAccess().has_value());
}

TEST(UndoParityTests, StepThatDoesNotMatchTheTextDoesNotBlockTheOthers) {
  UndoParityHarness h;
  h.dragRectBy(25.0, 0.0);
  const std::string moved = h.textEditor_.getText();
  ASSERT_THAT(moved, Ne(kParitySvg));
  // The text never had these bytes, so nothing can undo this step.
  h.app_.undoTimeline().record(
      "Does not match",
      UndoStep{.origin = UndoOrigin::Canvas,
               .changes = {UndoTextChange{.offset = 0, .oldBytes = "?????", .newBytes = "!!!!!"}}});
  h.replaceInSource("fill=\"blue\"", "fill=\"green\"");
  const std::string recolored = Replaced(moved, "blue", "green");
  h.expectPane(recolored);

  h.triggerUndo();
  h.expectPane(moved);
  // The step can use up one undo that changes nothing, or none.
  h.triggerUndo();
  if (h.textEditor_.getText() == moved) {
    h.expectPane(moved);
    h.triggerUndo();
  }
  h.expectPane(kParitySvg);

  h.triggerRedo();
  h.expectPane(moved);
  h.triggerRedo();
  if (h.textEditor_.getText() == moved) {
    h.expectPane(moved);
    h.triggerRedo();
  }
  h.expectPane(recolored);
}

/// An edit of the canvas that only queues its commands.
struct QueuedEdit {
  std::string_view name;
  std::function<void(EditorApp&)> queue;
};

/// Edits of the selected element, one for each way to record an undo step.
std::vector<QueuedEdit> QueuedEdits() {
  return {
      {"move in the paint order",
       [](EditorApp& app) {
         EXPECT_TRUE(app.reorderSelectedElement(EditorApp::ZOrder::BringToFront));
       }},
      {"rename", [](EditorApp& app) { EXPECT_TRUE(app.renameSelectedElement("renamed")); }},
      {"hide",
       [](EditorApp& app) { app.setElementVisible(app.selectedElements().front(), false); }},
      {"delete", [](EditorApp& app) { EXPECT_TRUE(app.deleteSelectionWithUndo()); }},
      {"stroke marker",
       [](EditorApp& app) {
         constexpr auto kPrefab = StrokeMarkerPrefab::FilledArrow;
         EXPECT_TRUE(ApplyStrokeMarkerPrefab(app, "marker-end", kPrefab));
       }},
      {"gesture",
       [](EditorApp& app) {
         app.beginUndoGesture("Paint");
         EXPECT_TRUE(app.setStylePropertyOnSelection("fill", "lime"));
         app.endUndoGesture();
       }},
  };
}

TEST(UndoParityTests, EditAfterADragReleasedDuringARenderIsAStepOfItsOwn) {
  for (const QueuedEdit& edit : QueuedEdits()) {
    SCOPED_TRACE(edit.name);
    UndoParityHarness inTurn;
    inTurn.dragRectBy(25.0, 0.0);
    inTurn.select("#r1");
    const std::string dragged = inTurn.textEditor_.getText();
    edit.queue(inTurn.app_);
    inTurn.finishFrame();
    const std::string edited = inTurn.textEditor_.getText();
    ASSERT_THAT(edited, Ne(dragged));

    UndoParityHarness h;
    h.dragDuringRender(Vector2d(20.0, 20.0), 25.0);
    h.select("#r1");
    edit.queue(h.app_);
    h.finishFrame();

    h.expectUndoAndRedoThrough({std::string(kParitySvg), dragged, edited});
  }
}

TEST(UndoParityTests, TwoEditsDuringOneRenderAreTwoSteps) {
  for (const QueuedEdit& first : QueuedEdits()) {
    for (const QueuedEdit& second : QueuedEdits()) {
      if (first.name == "delete" || first.name == second.name) {
        continue;
      }
      SCOPED_TRACE(std::string(first.name) + ", then " + std::string(second.name));
      UndoParityHarness h;
      h.select("#r1");
      first.queue(h.app_);
      second.queue(h.app_);
      h.finishFrame();
      const std::string edited = h.textEditor_.getText();

      h.triggerUndo();
      const std::string between = h.textEditor_.getText();
      EXPECT_THAT(between, Ne(edited));
      EXPECT_THAT(between, Ne(kParitySvg));
      h.triggerUndo();
      h.expectPane(kParitySvg);
      EXPECT_FALSE(h.app_.canUndo());
    }
  }
}

// The undo of an edit after the typed text must not take the typed text back.
TEST(UndoParityTests, TextTypedInThePaneDuringATextSessionIsAStepOfItsOwn) {
  UndoParityHarness h;
  std::vector<std::string> texts{std::string(kParitySvg)};
  TextTool tool;
  h.openTextSession(tool, "Hi");
  texts.push_back(h.textEditor_.getText());
  ASSERT_THAT(texts.back(), HasSubstr("Hi"));

  h.typeBefore("blue", "dark");
  h.pauseTyping();
  texts.push_back(h.textEditor_.getText());
  ASSERT_THAT(texts.back(), Eq(InsertedBefore(texts[1], "blue", "dark")));

  h.enterText(tool, "!");
  EXPECT_TRUE(tool.commit(h.app_));
  h.finishFrame();
  texts.push_back(h.textEditor_.getText());
  ASSERT_THAT(texts.back(), HasSubstr("Hi!"));

  h.expectUndoAndRedoThrough(texts);
}

TEST(UndoParityTests, TextSessionEmptiedAfterTextWasTypedInThePane) {
  UndoParityHarness h;
  std::vector<std::string> texts{std::string(kParitySvg)};
  TextTool tool;
  h.openTextSession(tool, "H");
  texts.push_back(h.textEditor_.getText());
  h.typeBefore("blue", "dark");
  h.pauseTyping();
  texts.push_back(h.textEditor_.getText());

  tool.backspace(h.app_);
  EXPECT_TRUE(tool.commit(h.app_));
  h.finishFrame();
  texts.push_back(h.textEditor_.getText());
  ASSERT_THAT(texts.back(), Not(HasSubstr("<text")));

  h.expectUndoAndRedoThrough(texts);
}

TEST(UndoParityTests, EditOfAnotherShapeDuringATextSessionIsAStepOfItsOwn) {
  UndoParityHarness h;
  std::vector<std::string> texts{std::string(kParitySvg)};
  TextTool tool;
  h.openTextSession(tool, "Hi");
  texts.push_back(h.textEditor_.getText());

  const std::optional<svg::SVGElement> rect = h.app_.document().document().querySelector("#r1");
  ASSERT_THAT(rect, Ne(std::nullopt));
  h.app_.setElementVisible(*rect, false);
  h.finishFrame();
  texts.push_back(h.textEditor_.getText());

  h.enterText(tool, "!");
  EXPECT_TRUE(tool.commit(h.app_));
  h.finishFrame();
  texts.push_back(h.textEditor_.getText());

  h.expectUndoAndRedoThrough(texts);
}

// The edit of the other shape still waits for the render when the text tool writes its next text.
TEST(UndoParityTests, EditOfAnotherShapeDuringARenderInATextSessionIsAStepOfItsOwn) {
  const auto hideRect = [](EditorApp& app) {
    const std::optional<svg::SVGElement> rect = app.document().document().querySelector("#r1");
    ASSERT_THAT(rect, Ne(std::nullopt));
    app.setElementVisible(*rect, false);
  };
  const auto recordSession = [&hideRect](UndoParityHarness& h, bool finishEachFrame) {
    std::vector<std::string> texts{std::string(kParitySvg)};
    const auto endEdit = [&h, &texts, finishEachFrame]() {
      if (finishEachFrame) {
        h.finishFrame();
        texts.push_back(h.textEditor_.getText());
      }
    };
    TextTool tool;
    h.openTextSession(tool, "Hi");
    texts.push_back(h.textEditor_.getText());
    hideRect(h.app_);
    endEdit();
    h.enterText(tool, "!");
    EXPECT_TRUE(tool.commit(h.app_));
    h.finishFrame();
    texts.push_back(h.textEditor_.getText());
    return texts;
  };
  UndoParityHarness inTurn;
  const std::vector<std::string> texts = recordSession(inTurn, /*finishEachFrame=*/true);
  ASSERT_THAT(texts, SizeIs(4));

  UndoParityHarness h;
  EXPECT_THAT(recordSession(h, /*finishEachFrame=*/false).back(), Eq(texts.back()));

  h.expectUndoAndRedoThrough(texts);
}

TEST(UndoParityTests, TextSessionOpenedAfterAnEditDuringARenderIsAStepOfItsOwn) {
  UndoParityHarness inTurn;
  inTurn.dragRectBy(25.0, 0.0);
  const std::string dragged = inTurn.textEditor_.getText();

  UndoParityHarness h;
  h.dragDuringRender(Vector2d(20.0, 20.0), 25.0);
  TextTool tool;
  h.openTextSession(tool, "Hi");
  EXPECT_TRUE(tool.commit(h.app_));
  h.finishFrame();
  const std::string edited = h.textEditor_.getText();
  ASSERT_THAT(edited, HasSubstr("Hi"));

  h.expectUndoAndRedoThrough({std::string(kParitySvg), dragged, edited});
}

TEST(UndoParityTests, UndoDuringATextSessionTakesBackItsTextFirst) {
  UndoParityHarness h;
  std::vector<std::string> texts{std::string(kParitySvg)};
  h.dragRectBy(25.0, 0.0);
  texts.push_back(h.textEditor_.getText());
  TextTool tool;
  h.openTextSession(tool, "Hi");
  texts.push_back(h.textEditor_.getText());
  ASSERT_THAT(texts.back(), HasSubstr("Hi"));

  h.expectUndoAndRedoThrough(texts);
}

TEST(UndoParityTests, TextSessionEmptiedAfterAnUndoAddsNoStep) {
  UndoParityHarness h;
  h.dragRectBy(25.0, 0.0);
  const std::string moved = h.textEditor_.getText();
  TextTool tool;
  h.openTextSession(tool, "H");
  h.triggerUndo();
  h.expectPane(moved);

  tool.backspace(h.app_);
  EXPECT_TRUE(tool.commit(h.app_));
  h.finishFrame();
  h.expectPane(moved);

  h.triggerUndo();
  h.expectPane(kParitySvg);
  EXPECT_FALSE(h.app_.canUndo());
}

// The text is an edit after the undo, so there is nothing left to redo.
TEST(UndoParityTests, RedoDuringATextSessionKeepsItsText) {
  UndoParityHarness h;
  h.dragRectBy(25.0, 0.0);
  h.triggerUndo();
  h.expectPane(kParitySvg);
  TextTool tool;
  h.openTextSession(tool, "Hi");
  const std::string typed = h.textEditor_.getText();
  ASSERT_THAT(typed, HasSubstr("Hi"));

  h.triggerRedo();

  h.expectPane(typed);
  h.triggerUndo();
  h.expectPane(kParitySvg);
}

// Undo of the rectangle's step changes the document during the session, which has no edit yet.
TEST(UndoParityTests, UndoDuringATextSessionWithoutAnEditTakesBackTheStepBefore) {
  UndoParityHarness h;
  h.dragRectBy(25.0, 0.0);
  const std::string moved = h.textEditor_.getText();
  const UndoStart session = h.app_.startUndoStep();

  h.triggerUndo();
  h.expectPane(kParitySvg);
  EXPECT_FALSE(session.partRecorded());

  h.triggerRedo();
  h.expectPane(moved);
  EXPECT_FALSE(session.partRecorded());
}

// Duplicate selects the copy, but only once its commands are applied.
TEST(UndoParityTests, RedoOfADuplicateWithAnotherEditInTheSameRenderSelectsTheCopy) {
  UndoParityHarness h;
  const std::optional<svg::SVGElement> rect = h.app_.document().document().querySelector("#r1");
  ASSERT_THAT(rect, Ne(std::nullopt));
  h.select("#r1");
  ASSERT_TRUE(h.app_.duplicateSelection());
  h.app_.setElementVisible(*rect, false);
  h.finishFrame();
  ASSERT_THAT(h.app_.selectedElements(), SizeIs(1));
  const RcString copyId = h.app_.selectedElements().front().id();
  ASSERT_THAT(copyId, Ne(RcString("r1")));

  h.triggerUndo();
  h.triggerUndo();
  h.expectPane(kParitySvg);
  h.triggerRedo();

  ASSERT_THAT(h.app_.selectedElements(), SizeIs(1));
  EXPECT_THAT(h.app_.selectedElements().front().id(), Eq(copyId));
}

TEST(UndoParityTests, TextTypedInThePaneDuringAPaintGestureIsAStepOfItsOwn) {
  UndoParityHarness h;
  std::vector<std::string> texts{std::string(kParitySvg)};
  h.select("#r1");
  h.app_.beginUndoGesture("Paint");
  ASSERT_TRUE(h.app_.setStylePropertyOnSelection("fill", "lime"));
  h.finishFrame();
  texts.push_back(h.textEditor_.getText());

  h.typeBefore("blue", "dark");
  h.pauseTyping();
  texts.push_back(h.textEditor_.getText());

  ASSERT_TRUE(h.app_.setStylePropertyOnSelection("fill", "teal"));
  h.finishFrame();
  h.app_.endUndoGesture();
  h.finishFrame();
  texts.push_back(h.textEditor_.getText());

  h.expectUndoAndRedoThrough(texts);
}

// The typed element is one more than the document may have. The canvas edit deletes another one, so
// the document accepts it. Undo gives the pane its text back, which is over the limit again.
TEST(UndoParityTests, UndoOfAnEditThatMakesRoomForTypedTextKeepsTheTypedText) {
  UndoParityHarness inTurn;
  inTurn.select("#c1");
  ASSERT_TRUE(inTurn.app_.deleteSelectionWithUndo());
  inTurn.finishFrame();

  UndoParityHarness h;
  h.app_.document().document().xmlDocument().setSourceEditTreeLimits(/*maximumTreeNodes=*/3,
                                                                     /*maximumTreeDepth=*/8);
  std::vector<std::string> texts{std::string(kParitySvg)};
  h.typeBefore("<rect", "<line/>");
  h.pauseTyping();
  texts.push_back(InsertedBefore(std::string(kParitySvg), "<rect", "<line/>"));
  h.expectPane(texts.back());
  ASSERT_TRUE(h.app_.document().hasLimitError());

  h.select("#c1");
  ASSERT_TRUE(h.app_.deleteSelectionWithUndo());
  h.finishFrame();
  texts.push_back(InsertedBefore(inTurn.textEditor_.getText(), "<rect", "<line/>"));
  h.expectPane(texts.back());
  ASSERT_FALSE(h.app_.document().hasDrafts());
  EXPECT_THAT(h.app_.document().sourceText(), Eq(texts.back()));

  h.triggerUndo();
  h.expectPane(texts[1]);
  EXPECT_TRUE(h.app_.document().hasLimitError());
  h.triggerRedo();
  h.expectUndoAndRedoThrough(texts);
}

TEST(UndoParityTests, SaveAsKeepsTheDocumentTheTypedTextAndTheHistory) {
  UndoParityHarness h(R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="200" height="200">
  <rect id="r1" x="10" y="10" width="30" height="30" fill="red"/>
  <use id="copy" href="second.svg#r1" y="100"/>
</svg>)svg");
  const auto named = [&h](const char* href) {
    const auto element = h.app_.document().document().resolveFragment(href);
    return element.has_value() ? element->id().str() : std::string();
  };
  h.app_.setCurrentFilePath("first.svg");
  std::vector<std::string> texts{h.textEditor_.getText()};
  h.dragRectBy(5.0, 0.0);
  texts.push_back(h.textEditor_.getText());
  h.typeBefore("<use", "<x y");
  h.pauseTyping();
  texts.push_back(InsertedBefore(texts.back(), "<use", "<x y"));
  h.expectPane(texts.back());
  ASSERT_TRUE(h.app_.document().hasDrafts());
  h.select("#r1");
  const svg::SVGElement selected = h.app_.selectedElements().front();
  const svg::SVGDocumentHandle document = h.app_.document().document().handle();
  const std::uint64_t generation = h.app_.document().documentGeneration();
  ASSERT_THAT(named("second.svg#r1"), Eq(""));

  EXPECT_TRUE(h.app_.setCurrentFilePath("second.svg"));
  EXPECT_THAT(named("second.svg#r1"), Eq("r1"));
  EXPECT_TRUE(h.app_.document().document().handle() == document);
  EXPECT_THAT(h.app_.document().documentGeneration(), Eq(generation));
  EXPECT_THAT(h.app_.selectedElements(), SizeIs(1));
  EXPECT_TRUE(h.app_.selectedElement() == selected);
  EXPECT_TRUE(h.app_.document().hasDrafts());
  h.expectPane(texts.back());

  h.dragRectBy(7.0, 0.0);
  texts.push_back(h.textEditor_.getText());
  ASSERT_THAT(texts[3], Ne(texts[2]));
  h.expectUndoAndRedoThrough(texts);
  EXPECT_TRUE(h.app_.document().document().handle() == document);
  EXPECT_THAT(h.app_.document().documentGeneration(), Eq(generation));
  EXPECT_THAT(named("second.svg#r1"), Eq("r1"));
}

}  // namespace
}  // namespace donner::editor
