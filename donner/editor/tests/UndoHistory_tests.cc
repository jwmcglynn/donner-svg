/// @file
/// Undo and redo of each kind of edit restore the source, the document, the drafts and the
/// selection.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <functional>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "donner/base/Vector2.h"
#include "donner/editor/DocumentSyncController.h"
#include "donner/editor/EditorApp.h"
#include "donner/editor/SelectTool.h"
#include "donner/editor/TextEditor.h"
#include "donner/editor/UndoTimeline.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/SVGElement.h"
#include "donner/svg/source/SourceView.h"
#include "donner/svg/source/tests/SourceViewTestUtils.h"

namespace donner::editor {
namespace {

using svg::source::TextEdit;
using testing::EndsWith;
using testing::Eq;
using testing::IsEmpty;
using testing::Ne;

/// The two `<rect>` elements have no id and differ only in their place.
constexpr std::string_view kSource =
    R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="200" height="200">
  <!-- note -->
  <line id="first" x1="1"/>
  <rect x="10" y="10" width="30" height="30" fill="red"/>
  <rect x="60" y="10" width="30" height="30" fill="red"/>
  <g id="group">
    <circle id="c1" cx="120" cy="120" r="20" fill="blue"/>
    <circle id="c2" cx="170" cy="120" r="20" fill='blue'/>
  </g>
  <g>
    <path id="p1" d="M0 0"/>
    <path id="p2" d="M0 0"/>
  </g>
  <text id="t" x="10" y="190">words &amp; more</text>
  <line id="last" x1="1"/>
</svg>
)svg";

/// What undo and redo must restore.
struct EditorState {
  std::string source;                         ///< Accepted text.
  std::string pane;                           ///< Text of the source pane.
  std::vector<std::string> selectedOpenings;  ///< Place and opening tag of the selected elements.

  /// Compare all members.
  bool operator==(const EditorState&) const = default;

  friend std::ostream& operator<<(std::ostream& os, const EditorState& state) {
    os << "source: " << state.source << "\npane: " << state.pane;
    for (const std::string& opening : state.selectedOpenings) {
      os << "\nselected: " << opening;
    }
    return os;
  }
};

/// An editor with its source pane, which shows all bytes of the file.
class Editor {
public:
  explicit Editor(std::string_view source = kSource) : controller_(std::string(source)) {
    EXPECT_TRUE(app_.loadFromString(source));
    app_.setCleanSourceText(source);
    textEditor_.setText(source);
    textEditor_.resetTextChanged();
  }

  EditorApp& app() { return app_; }

  svg::source::SourceView& view() { return app_.document().sourceView(); }

  EditorState state() {
    EditorState state{std::string(view().sourceText()), textEditor_.getText(), {}};
    for (const svg::SVGElement& element : app_.selectedElements()) {
      const std::optional<SourceRange> range = view().openingTagRange(element);
      if (!range) {
        state.selectedOpenings.emplace_back("an element that is not in the source");
        continue;
      }
      const std::size_t start = range->start.offset.value();
      state.selectedOpenings.push_back(
          std::to_string(start) + " " +
          state.source.substr(start, range->end.offset.value() - start));
    }
    return state;
  }

  void select(const std::vector<std::string>& selectors) {
    std::vector<svg::SVGElement> elements;
    for (const std::string& selector : selectors) {
      elements.push_back(app_.document().document().querySelector(selector).value());
    }
    app_.setSelection(std::move(elements));
  }

  void drag(const Vector2d& start, const Vector2d& offset) {
    selectTool_.onMouseDown(app_, start, MouseModifiers{});
    selectTool_.onMouseMove(app_, start + offset, /*buttonHeld=*/true);
    selectTool_.onMouseUp(app_, start + offset);
  }

  /// Type into the source pane.
  void type(const TextEdit& edit) {
    const std::size_t start = textEditor_.getText().find(edit.needle);
    ASSERT_THAT(start, Ne(std::string::npos)) << edit.needle;
    textEditor_.setSelection(textEditor_.getCoordinatesAtByteOffset(start),
                             textEditor_.getCoordinatesAtByteOffset(start + edit.needle.size()));
    textEditor_.insertText(edit.replacement);
  }

  /// Bring the source pane, the document and the history up to date.
  void settle() {
    controller_.flushPendingTextEdits(app_, textEditor_);
    (void)app_.flushFrame();
    controller_.applyPendingWritebacks(app_, selectTool_, textEditor_);
  }

  void undo() {
    app_.undo();
    settle();
  }

  void redo() {
    app_.redo();
    settle();
  }

private:
  EditorApp app_;
  SelectTool selectTool_;
  TextEditor textEditor_;
  DocumentSyncController controller_;
};

/// One edit that a user makes.
struct Operation {
  std::string name;
  std::vector<std::string> selectors;  ///< Elements to select first.
  std::function<void(Editor&)> apply;
  bool undoSelects = true;  ///< Whether undo selects the same elements again.

  friend std::ostream& operator<<(std::ostream& os, const Operation& param) {
    return os << param.name;
  }
};

const std::string kFirstRect = "line + rect";
const std::string kSecondRect = "rect + rect";

Operation Type(std::string name, TextEdit edit) {
  return Operation{std::move(name), {}, [edit](Editor& editor) { editor.type(edit); }};
}

std::vector<Operation> Operations() {
  return {
      Operation{"DragOneOfTwoEqualShapes",
                {kSecondRect},
                [](Editor& editor) { editor.drag(Vector2d(75, 25), Vector2d(5, 7)); }},
      Operation{"DragSeveralShapes",
                {kFirstRect, kSecondRect, "#c1"},
                [](Editor& editor) { editor.drag(Vector2d(25, 25), Vector2d(5, 7)); }},
      Operation{"DeleteShape",
                {kFirstRect},
                [](Editor& editor) { EXPECT_TRUE(editor.app().deleteSelectionWithUndo()); }},
      Operation{"DeleteGroup",
                {"#group"},
                [](Editor& editor) { EXPECT_TRUE(editor.app().deleteSelectionWithUndo()); }},
      Operation{"DeleteSeveralElements",
                {kFirstRect, "#c2", "#t"},
                [](Editor& editor) { EXPECT_TRUE(editor.app().deleteSelectionWithUndo()); }},
      Operation{"Duplicate",
                {kSecondRect, "#c1"},
                [](Editor& editor) { EXPECT_TRUE(editor.app().duplicateSelection()); }},
      Operation{"SendToBack",
                {"#c2"},
                [](Editor& editor) {
                  EXPECT_TRUE(editor.app().reorderSelectedElement(EditorApp::ZOrder::SendToBack));
                }},
      Operation{"Group",
                {kFirstRect, kSecondRect},
                [](Editor& editor) { EXPECT_TRUE(editor.app().groupSelection()); },
                /*undoSelects=*/false},
      Operation{"Ungroup",
                {"#group + g"},
                [](Editor& editor) { EXPECT_TRUE(editor.app().ungroupSelection()); },
                /*undoSelects=*/false},
      Operation{"Hide",
                {"#c1"},
                [](Editor& editor) {
                  editor.app().setElementVisible(
                      editor.app().document().document().querySelector("#c1").value(), false);
                }},
      Operation{"GestureWithSeveralAttributes",
                {kSecondRect, "#c2"},
                [](Editor& editor) {
                  editor.app().beginUndoGesture("Paint");
                  EXPECT_TRUE(editor.app().setAttributeOnSelection("fill", "green"));
                  (void)editor.app().flushFrame();
                  EXPECT_TRUE(editor.app().setAttributeOnSelection("stroke", "a&b"));
                  (void)editor.app().flushFrame();
                  editor.app().endUndoGesture();
                }},
      Type("TypeValue", {"fill=\"blue\"", "fill=\"green\""}),
      Type("TypeNewElement", {"<g id", "<ellipse id=\"new\"/>\n  <g id"}),
      Type("TypeTagName", {"<circle id=\"c1\"", "<ellipse id=\"c1\""}),
      Type("TypeText", {"&amp;", "\xC3\xA9 &lt; <tspan>x</tspan>"}),
      Type("TypeAttributeOfAGroup", {"<g id=\"group\">", "<g id=\"group\" display=\"none\">"}),
  };
}

/// Drafts that are open during the edit.
struct OpenDrafts {
  std::string name;
  std::vector<TextEdit> edits;

  friend std::ostream& operator<<(std::ostream& os, const OpenDrafts& param) {
    return os << param.name;
  }
};

std::vector<OpenDrafts> DraftPlaces() {
  const TextEdit inFront{"id=\"first\" x1=\"1\"", "id=\"first\" x1=1000000"};
  const TextEdit behind{"id=\"last\" x1=\"1\"", "id=\"last\" x1="};
  return {OpenDrafts{"NoDraft", {}}, OpenDrafts{"DraftInFront", {inFront}},
          OpenDrafts{"DraftBehind", {behind}}, OpenDrafts{"DraftsAround", {inFront, behind}}};
}

using UndoParam = std::tuple<Operation, OpenDrafts>;

class UndoOfEditTest : public testing::TestWithParam<UndoParam> {};

TEST_P(UndoOfEditTest, RestoresEverything) {
  const auto& [operation, drafts] = GetParam();
  Editor editor;
  for (const TextEdit& edit : drafts.edits) {
    editor.type(edit);
    editor.settle();
  }
  EXPECT_THAT(editor.view().hasDrafts(), Eq(!drafts.edits.empty()));
  editor.select(operation.selectors);
  EditorState before = editor.state();
  const std::size_t entries = editor.app().undoTimeline().entryCount();

  operation.apply(editor);
  editor.settle();
  const EditorState after = editor.state();
  EXPECT_THAT(after.source, Ne(before.source));
  EXPECT_THAT(after.source, EndsWith("</svg>\n"));
  EXPECT_THAT(editor.view().paneText(), Eq(after.pane));
  EXPECT_THAT(editor.app().undoTimeline().entryCount(), Eq(entries + 1));

  if (!operation.undoSelects) {
    before.selectedOpenings.clear();
  }
  editor.undo();
  EXPECT_THAT(editor.state(), Eq(before));
  EXPECT_THAT(editor.view().paneText(), Eq(before.pane));

  editor.redo();
  EXPECT_THAT(editor.state(), Eq(after));
  EXPECT_THAT(editor.view().paneText(), Eq(after.pane));

  editor.undo();
  EXPECT_THAT(editor.state(), Eq(before));

  // A repaired draft shows whether it was still at its place.
  for (const TextEdit& edit : drafts.edits) {
    editor.type({edit.replacement, edit.needle});
    editor.settle();
  }
  EXPECT_THAT(editor.state().source, Eq(kSource));
  EXPECT_THAT(DifferencesInContent(editor.view()), IsEmpty());
}

INSTANTIATE_TEST_SUITE_P(Edits, UndoOfEditTest,
                         testing::Combine(testing::ValuesIn(Operations()),
                                          testing::ValuesIn(DraftPlaces())),
                         [](const testing::TestParamInfo<UndoParam>& info) {
                           return std::get<0>(info.param).name + "_" + std::get<1>(info.param).name;
                         });

/// An edit of an opening tag in front of the drafts.
struct TagOperation {
  std::string name;
  std::vector<std::string> selectors;  ///< Elements to select first.
  std::function<void(Editor&)> apply;
  TextEdit change;  ///< Change of the bytes.

  friend std::ostream& operator<<(std::ostream& os, const TagOperation& param) {
    return os << param.name;
  }
};

TagOperation TypeTag(std::string name, TextEdit change) {
  return TagOperation{
      std::move(name), {}, [change](Editor& editor) { editor.type(change); }, change};
}

void SetFillOfSelection(Editor& editor) {
  editor.app().beginUndoGesture("Paint");
  EXPECT_TRUE(editor.app().setAttributeOnSelection("fill", "green"));
  (void)editor.app().flushFrame();
  editor.app().endUndoGesture();
}

using TagUndoParam = std::tuple<TagOperation, OpenDrafts>;

class UndoInFrontOfInnerDraftsTest : public testing::TestWithParam<TagUndoParam> {
protected:
  /// Compare the texts of \p editor with \p pane, and the source with the two texts it can have.
  void expectTexts(Editor& editor, const std::string& pane) {
    EXPECT_THAT(editor.state().pane, Eq(pane));
    EXPECT_THAT(editor.view().paneText(), Eq(pane));
    EXPECT_THAT(editor.state().source, testing::AnyOf(Eq(kSource), Eq(changed_)));
  }

  std::string changed_ = ApplyToText(std::string(kSource), std::get<0>(GetParam()).change);
};

/// The drafts are inside the element. Undo makes its opening tag shorter or longer again.
TEST_P(UndoInFrontOfInnerDraftsTest, KeepsAllBytes) {
  const auto& [operation, drafts] = GetParam();
  Editor editor;
  std::string before(kSource);
  for (const TextEdit& edit : drafts.edits) {
    editor.type(edit);
    editor.settle();
    before = ApplyToText(before, edit);
  }
  EXPECT_TRUE(editor.view().hasDrafts());
  expectTexts(editor, before);

  std::string after = ApplyToText(before, operation.change);
  editor.select(operation.selectors);
  operation.apply(editor);
  editor.settle();
  expectTexts(editor, after);
  editor.undo();
  expectTexts(editor, before);
  editor.redo();
  expectTexts(editor, after);

  for (const TextEdit& edit : drafts.edits) {
    const TextEdit repair{edit.replacement, edit.needle};
    editor.type(repair);
    editor.settle();
    after = ApplyToText(after, repair);
    expectTexts(editor, after);
  }
  EXPECT_FALSE(editor.view().hasDrafts());
  EXPECT_THAT(editor.state().source, Eq(changed_));
  EXPECT_THAT(DifferencesInContent(editor.view()), IsEmpty());
}

const TextEdit kInnerDraft{"cx=\"120\"", "cx=120"};
const TextEdit kLaterInnerDraft{"cx=\"170\"", "cx=\"170"};

INSTANTIATE_TEST_SUITE_P(
    Edits, UndoInFrontOfInnerDraftsTest,
    testing::Combine(
        testing::Values(
            TagOperation{"SetAttribute",
                         {"#group"},
                         &SetFillOfSelection,
                         {"<g id=\"group\">", "<g id=\"group\" fill=\"green\">"}},
            TypeTag("TypeAttribute", {"<g id=\"group\">", "<g id=\"group\" display=\"none\">"}),
            TypeTag("TypeShorterValue", {"id=\"group\"", "id=\"g\""}),
            TypeTag("TypeWithoutAttribute", {"<g id=\"group\">", "<g>"}),
            TypeTag("TypeRootAttribute", {" width=\"200\" height=\"200\"", " width=\"200\""})),
        testing::Values(OpenDrafts{"OneDraft", {kInnerDraft}},
                        OpenDrafts{"TwoDrafts", {kInnerDraft, kLaterInnerDraft}},
                        OpenDrafts{"TwoDraftsFromTheEnd", {kLaterInnerDraft, kInnerDraft}})),
    [](const testing::TestParamInfo<TagUndoParam>& info) {
      return std::get<0>(info.param).name + "_" + std::get<1>(info.param).name;
    });

/// Undo goes back through every state of a session with canvas and source edits, and redo goes
/// forward through the same states.
TEST(UndoHistory, WalksThroughEveryState) {
  Editor editor;
  std::vector<EditorState> states{editor.state()};
  const std::vector<Operation> operations = Operations();
  for (const std::string_view name :
       {"TypeValue", "DragSeveralShapes", "TypeText", "Duplicate", "Hide", "TypeNewElement",
        "SendToBack", "DragOneOfTwoEqualShapes", "TypeTagName", "Group", "DeleteGroup"}) {
    SCOPED_TRACE(name);
    const auto operation = std::ranges::find(operations, name, &Operation::name);
    ASSERT_THAT(operation, Ne(operations.end()));
    editor.select(operation->selectors);
    operation->apply(editor);
    editor.settle();
    states.push_back(editor.state());
    EXPECT_THAT(states.back().source, Ne(states[states.size() - 2].source));
  }
  for (std::size_t i = states.size() - 1; i > 0; --i) {
    SCOPED_TRACE(i);
    editor.undo();
    EXPECT_THAT(editor.state().source, Eq(states[i - 1].source));
    EXPECT_THAT(editor.state().pane, Eq(states[i - 1].pane));
  }
  EXPECT_FALSE(editor.app().canUndo());
  for (std::size_t i = 1; i < states.size(); ++i) {
    SCOPED_TRACE(i);
    editor.redo();
    EXPECT_THAT(editor.state().source, Eq(states[i].source));
    EXPECT_THAT(editor.state().pane, Eq(states[i].pane));
  }
  EXPECT_FALSE(editor.app().canRedo());
  EXPECT_THAT(DifferencesInContent(editor.view()), IsEmpty());
}

/// The draft becomes part of the document before the older canvas edit is undone.
TEST(UndoHistory, CanvasEditIsUndoneAfterADraftWasRepaired) {
  Editor editor;
  editor.select({kSecondRect});
  editor.drag(Vector2d(75, 25), Vector2d(5, 7));
  editor.settle();
  const std::string dragged = editor.state().pane;
  editor.type({"id=\"first\" x1=\"1\"", "id=\"first\" x1=1000000"});
  editor.settle();
  EXPECT_TRUE(editor.view().hasDrafts());
  editor.type({"x1=1000000", "x1=\"1000000\""});
  editor.settle();
  EXPECT_FALSE(editor.view().hasDrafts());

  editor.undo();
  EXPECT_TRUE(editor.view().hasDrafts());
  editor.undo();
  EXPECT_FALSE(editor.view().hasDrafts());
  EXPECT_THAT(editor.state().pane, Eq(dragged));
  editor.undo();
  EXPECT_THAT(editor.state().pane, Eq(kSource));
  EXPECT_THAT(editor.state().source, Eq(kSource));
  EXPECT_THAT(DifferencesInContent(editor.view()), IsEmpty());
}

/// Expect that the pane and the document of \p editor have the text \p expected.
void ExpectText(Editor& editor, std::string_view expected) {
  EXPECT_THAT(editor.state().pane, Eq(expected));
  EXPECT_THAT(editor.view().paneText(), Eq(expected));
  EXPECT_THAT(editor.state().source, Eq(expected));
}

/// \ref kSource with \p ending behind the root element instead of its line break.
std::string SourceWithEnding(std::string_view ending) {
  return std::string(kSource.substr(0, kSource.size() - 1)) + std::string(ending);
}

const TextEdit kDragOfSecondRect{
    R"svg(<rect x="60" y="10" width="30" height="30" fill="red"/>)svg",
    R"svg(<rect x="60" y="10" width="30" height="30" fill="red" transform="translate(5, 7)"/>)svg"};

/// Drag the element that \ref kDragOfSecondRect changes.
void DragSecondRect(Editor& editor) {
  editor.select({kSecondRect});
  editor.drag(Vector2d(75, 25), Vector2d(5, 7));
  editor.settle();
}

TEST(UndoHistory, EditsAndUndoKeepTheEndingOfTheFile) {
  for (const std::string_view ending : {"", "\n", "\n\n", "\r\n"}) {
    SCOPED_TRACE(testing::PrintToString(ending));
    const std::string source = SourceWithEnding(ending);
    const std::string dragged = ApplyToText(source, kDragOfSecondRect);
    const TextEdit recolor{"fill=\"blue\"", "fill=\"green\""};
    const std::string recolored = ApplyToText(dragged, recolor);
    Editor editor(source);

    DragSecondRect(editor);
    ExpectText(editor, dragged);
    editor.type(recolor);
    editor.settle();
    ExpectText(editor, recolored);

    editor.undo();
    ExpectText(editor, dragged);
    editor.undo();
    ExpectText(editor, source);
    editor.redo();
    ExpectText(editor, dragged);
    editor.redo();
    ExpectText(editor, recolored);
  }
}

TEST(UndoHistory, TypedEndingOfTheFileStays) {
  const std::string with = SourceWithEnding("\n");
  const std::string without = SourceWithEnding("");
  for (const bool typeLineBreak : {true, false}) {
    SCOPED_TRACE(typeLineBreak ? "line break typed" : "line break deleted");
    const std::string& source = typeLineBreak ? without : with;
    const std::string& typed = typeLineBreak ? with : without;
    Editor editor(source);
    editor.type(typeLineBreak ? TextEdit{"</svg>", "</svg>\n"} : TextEdit{"</svg>\n", "</svg>"});
    editor.settle();
    ExpectText(editor, typed);

    DragSecondRect(editor);
    ExpectText(editor, ApplyToText(typed, kDragOfSecondRect));

    editor.undo();
    ExpectText(editor, typed);
    editor.undo();
    ExpectText(editor, source);
    editor.redo();
    ExpectText(editor, typed);
  }
}

UndoStep StepOf(std::string oldBytes, std::string newBytes) {
  return UndoStep{
      .changes = {UndoTextChange{
          .offset = 0, .oldBytes = std::move(oldBytes), .newBytes = std::move(newBytes)}}};
}

TEST(UndoHistory, CommitWithoutATransactionRecordsNothing) {
  UndoTimeline timeline;
  timeline.commitTransaction();
  timeline.appendTransactionChanges(StepOf("a", "b").changes);
  timeline.commitTransaction({1});
  EXPECT_FALSE(timeline.inTransaction());
  EXPECT_THAT(timeline.entryCount(), Eq(0u));
  EXPECT_FALSE(timeline.canUndo());
  EXPECT_THAT(timeline.revision(), Eq(UndoTimeline().revision()));
}

TEST(UndoHistory, TransactionWithoutChangesRecordsNothing) {
  UndoTimeline timeline;
  timeline.record("A", StepOf("a", "b"));
  ASSERT_THAT(timeline.undo(), Ne(std::nullopt));
  timeline.beginTransaction("Empty");
  timeline.commitTransaction();
  EXPECT_FALSE(timeline.inTransaction());
  EXPECT_THAT(timeline.entryCount(), Eq(2u));
  EXPECT_TRUE(timeline.canRedo());
}

TEST(UndoHistory, NewEditEndsRedo) {
  UndoTimeline timeline;
  timeline.record("A", StepOf("a", "b"));
  ASSERT_THAT(timeline.undo(), Ne(std::nullopt));
  EXPECT_TRUE(timeline.canRedo());
  timeline.record("B", StepOf("a", "c"));
  EXPECT_FALSE(timeline.canRedo());
  EXPECT_THAT(timeline.redo(), Eq(std::nullopt));
}

TEST(UndoHistory, ClearEndsRedoAndTheOpenTransaction) {
  UndoTimeline timeline;
  timeline.record("A", StepOf("a", "b"));
  ASSERT_THAT(timeline.undo(), Ne(std::nullopt));
  timeline.beginTransaction("Open");
  timeline.clear();
  EXPECT_FALSE(timeline.inTransaction());
  EXPECT_FALSE(timeline.canUndo());
  EXPECT_FALSE(timeline.canRedo());
  EXPECT_THAT(timeline.nextUndoLabel(), Eq(std::nullopt));
}

}  // namespace
}  // namespace donner::editor
