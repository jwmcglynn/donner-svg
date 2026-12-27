#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <string>
#include <string_view>

#include "donner/base/Transform.h"
#include "donner/base/Vector2.h"
#include "donner/editor/DocumentSyncController.h"
#include "donner/editor/EditorApp.h"
#include "donner/editor/SelectTool.h"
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
  UndoParityHarness() : controller_(std::string(kParitySvg)) {
    EXPECT_TRUE(app_.loadFromString(kParitySvg));
    app_.setCleanSourceText(kParitySvg);
    textEditor_.setText(kParitySvg);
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

}  // namespace
}  // namespace donner::editor
