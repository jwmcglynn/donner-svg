#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "donner/base/Transform.h"
#include "donner/base/Vector2.h"
#include "donner/editor/DocumentSyncController.h"
#include "donner/editor/EditorApp.h"
#include "donner/editor/SelectTool.h"
#include "donner/editor/ShapeTool.h"
#include "donner/editor/TextEditor.h"
#include "donner/svg/SVGGraphicsElement.h"

namespace donner::editor {
namespace {

using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::Ne;
using ::testing::Not;
using ::testing::Optional;

constexpr std::string_view kParitySvg =
    R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="200" height="200">
  <rect id="r1" x="10" y="10" width="30" height="30" fill="red"/>
  <circle id="c1" cx="120" cy="120" r="20" fill="blue"/>
</svg>)svg";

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
  constexpr std::string_view kSvg =
      R"svg(<svg xmlns="http://www.w3.org/2000/svg"><path id="p1"/>)svg"
      R"svg(<g>ab<rect id="r" x="1"/>cd</g><path id="p2"/></svg>)svg";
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

}  // namespace
}  // namespace donner::editor
