/// @file
/// The source pane beside text that the document has not accepted. The pane then has more text than
/// the document, so a position in one is not the same position in the other.

#define IMGUI_DEFINE_MATH_OPERATORS
#include <cfloat>

#include "donner/editor/tests/EditorShellTestFixture.h"

namespace donner::editor {

namespace {

constexpr std::string_view kStyle = "<style>.a { fill: red }</style>";
constexpr std::string_view kStyledRect = R"(<rect id="styled" class="a" width="30" height="30"/>)";
constexpr std::string_view kMiddleRect = R"(<rect id="middle" x="40" width="30" height="30"/>)";
constexpr std::string_view kLastRect = R"(<rect id="last" x="80" width="30" height="30"/>)";
constexpr std::string_view kPaint =
    R"(<linearGradient id="paint"><stop offset="0" stop-color="red"/></linearGradient>)";
constexpr std::string_view kPaintedRect =
    R"svg(<rect id="painted" x="120" width="30" height="30" fill="url(#paint)"/>)svg";
/// Text that is not valid XML in front of a tag. It ends its line, so it also moves later lines.
constexpr std::string_view kBrokenText = "<x y\n";

/// Document with one element on each line, without indentation, so that the second column of a line
/// lies in the tag that starts it.
std::string PaneSvg() {
  return std::format(
      "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"200\" height=\"200\">\n"
      "{}\n{}\n{}\n{}\n{}\n{}\n</svg>",
      kStyle, kStyledRect, kMiddleRect, kLastRect, kPaint, kPaintedRect);
}

/// Where the broken text of a test is.
struct BrokenTextPlace {
  std::string_view name;    ///< Name of the place in the test's name.
  std::string_view before;  ///< Text that the broken text is typed in front of.
};

void PrintTo(const BrokenTextPlace& place, std::ostream* os) {
  *os << place.name;
}

/// Range of the first \p text in the pane.
SourceByteRange PaneRangeOf(const EditorShell& shell, std::string_view text) {
  const std::size_t start = EditorShellTestAccess::Source(shell).getText().find(text);
  EXPECT_NE(start, std::string::npos) << text;
  return SourceByteRange{start, start + text.size()};
}

/// Line of the first \p text in the pane.
int PaneLineOf(const EditorShell& shell, std::string_view text) {
  return EditorShellTestAccess::Source(shell)
      .getCoordinatesAtByteOffset(PaneRangeOf(shell, text).start)
      .line;
}

/// Type \p text in front of the first \p needle of the pane, and wait for the pause that sends it.
void TypeBefore(EditorShell& shell, std::string_view needle, std::string_view text) {
  TextEditor& source = EditorShellTestAccess::Source(shell);
  source.setCursorPosition(source.getCoordinatesAtByteOffset(PaneRangeOf(shell, needle).start));
  source.insertText(text);
  EditorApp& app = EditorShellTestAccess::App(shell);
  DocumentSyncController& sync = EditorShellTestAccess::SyncController(shell);
  sync.handleTextEdits(app, source, /*deltaSeconds=*/0.0f);
  sync.handleTextEdits(app, source, /*deltaSeconds=*/0.2f);
  ASSERT_THAT(source.getText(), testing::Eq(app.document().paneText()));
}

svg::SVGElement ElementById(EditorShell& shell, std::string_view id) {
  return EditorShellTestAccess::App(shell)
      .document()
      .document()
      .querySelector(std::format("#{}", id))
      .value();
}

/// Draw the source pane with the pointer at \p mouse.
void DrawSourcePane(gui::EditorWindow& window, EditorShell& shell, const ImVec2& mouse,
                    bool pressed) {
  ImGuiIO& io = ImGui::GetIO();
  io.AddMousePosEvent(mouse.x, mouse.y);
  io.AddMouseButtonEvent(0, pressed);
  window.beginFrame();
  EditorShellTestAccess::RenderSourcePane(shell, /*paneOriginY=*/0.0f, /*paneHeight=*/400.0f,
                                          /*paneWidth=*/500.0f, window.editorFonts().code);
  window.endFrame();
}

/// Show the source pane, so that its lines have a place on the screen.
void ShowSourcePane(gui::EditorWindow& window, EditorShell& shell) {
  EditorShellTestAccess::SetSourcePaneVisible(shell, true);
  EditorShellTestAccess::SetSourceFocusMode(shell, false);
  EditorShellTestAccess::Source(shell).setWordWrapEnabled(false);
  ImGui::GetIO().ConfigInputTrickleEventQueue = false;
  DrawSourcePane(window, shell, {10.0f, 10.0f}, false);
  ASSERT_NE(FindSourceEditorWindow(), nullptr);
}

/// Click into the tag that starts \p line.
void ClickLine(gui::EditorWindow& window, EditorShell& shell, int line) {
  const ImVec2 point = EditorShellTestAccess::SourceLinePoint(shell, line, /*gutter=*/false);
  DrawSourcePane(window, shell, point, false);
  // An earlier test may have clicked here just before, and this must not be a double click.
  ImGui::GetIO().MouseClickedTime[0] = -FLT_MAX;
  DrawSourcePane(window, shell, point, true);
  DrawSourcePane(window, shell, point, false);
  ASSERT_THAT(EditorShellTestAccess::Source(shell).getCursorPosition(),
              testing::Eq(Coordinates(line, 1)));
}

/// Press on the gutter of line \p from and move to line \p to, without letting go.
void DragGutter(gui::EditorWindow& window, EditorShell& shell, int from, int to) {
  const ImVec2 start = EditorShellTestAccess::SourceLinePoint(shell, from, /*gutter=*/true);
  DrawSourcePane(window, shell, start, false);
  DrawSourcePane(window, shell, start, true);
  DrawSourcePane(window, shell, EditorShellTestAccess::SourceLinePoint(shell, to, false), true);
}

/// Let go of the gutter at line \p line, and bring the edit into the document and the pane.
void DropGutter(gui::EditorWindow& window, EditorShell& shell, int line) {
  const ImVec2 point = EditorShellTestAccess::SourceLinePoint(shell, line, /*gutter=*/false);
  DrawSourcePane(window, shell, point, false);
  EditorApp& app = EditorShellTestAccess::App(shell);
  (void)app.flushFrame();
  SelectTool tool;
  EditorShellTestAccess::SyncController(shell).applyPendingWritebacks(
      app, tool, EditorShellTestAccess::Source(shell));
}

std::string PaneTextAt(const EditorShell& shell, SourceByteRange range) {
  return EditorShellTestAccess::Source(shell).getText().substr(range.start,
                                                               range.end - range.start);
}

class EditorShellPaneOffsetsTest : public testing::TestWithParam<BrokenTextPlace> {
protected:
  void SetUp() override {
    window_ = &AcquireReusableHiddenWindow();
    if (!window_->valid()) {
      GTEST_SKIP() << "GL-backed hidden editor window is unavailable on this host";
    }
    shell_.emplace(*window_, OptionsWithSource(PaneSvg()));
    ASSERT_TRUE(shell_->valid());
    ASSERT_NO_FATAL_FAILURE(TypeBefore(*shell_, GetParam().before, kBrokenText));
    ASSERT_TRUE(EditorShellTestAccess::App(*shell_).document().hasDrafts());
    ASSERT_THAT(EditorShellTestAccess::App(*shell_).document().sourceText(),
                testing::Eq(PaneSvg()));
    ASSERT_NO_FATAL_FAILURE(ShowSourcePane(*window_, *shell_));
  }

  gui::EditorWindow* window_ = nullptr;
  std::optional<EditorShell> shell_;
};

}  // namespace

TEST_P(EditorShellPaneOffsetsTest, CaretSelectsTheElement) {
  EditorApp& app = EditorShellTestAccess::App(*shell_);
  const int line = PaneLineOf(*shell_, kMiddleRect);

  ASSERT_NO_FATAL_FAILURE(ClickLine(*window_, *shell_, line));

  EXPECT_THAT(app.selectedElements(), testing::ElementsAre(ElementById(*shell_, "middle")));
}

TEST_P(EditorShellPaneOffsetsTest, CaretInBrokenTextKeepsTheSelection) {
  EditorApp& app = EditorShellTestAccess::App(*shell_);
  const svg::SVGElement middle = ElementById(*shell_, "middle");
  app.setSelection(middle);

  ASSERT_NO_FATAL_FAILURE(ClickLine(*window_, *shell_, PaneLineOf(*shell_, kBrokenText)));

  EXPECT_THAT(app.selectedElements(), testing::ElementsAre(middle));
}

TEST_P(EditorShellPaneOffsetsTest, SelectionHighlightsItsSourceAndFocusesItsLines) {
  EditorShellTestAccess::App(*shell_).setSelection(ElementById(*shell_, "middle"));
  EditorShellTestAccess::SetSourceFocusMode(*shell_, true);

  TextEditor& source = EditorShellTestAccess::Source(*shell_);
  EXPECT_THAT(source.getSelectedText(), testing::Eq(kMiddleRect));
  const auto isLineInFocus = [this, &source](std::string_view text) {
    source.setCursorPosition(Coordinates(PaneLineOf(*shell_, text), 0));
    return source.isCursorInsideFocusRange();
  };
  EXPECT_TRUE(isLineInFocus(kMiddleRect));
  EXPECT_FALSE(isLineInFocus(kStyledRect));
  EXPECT_FALSE(isLineInFocus(kLastRect));
}

TEST_P(EditorShellPaneOffsetsTest, PointerFindsTheElement) {
  const int line = PaneLineOf(*shell_, kMiddleRect);
  DrawSourcePane(*window_, *shell_, EditorShellTestAccess::SourceLinePoint(*shell_, line, false),
                 false);

  const std::vector<svg::SVGElement> hovered =
      EditorShellTestAccess::CombinedSourcePreviewElements(*shell_);
  EXPECT_THAT(hovered, testing::ElementsAre(ElementById(*shell_, "middle")));
  EXPECT_THAT(EditorShellTestAccess::SourceHoverRangesForElements(*shell_, hovered),
              testing::ElementsAre(PaneRangeOf(*shell_, kMiddleRect)));
}

TEST_P(EditorShellPaneOffsetsTest, PointerOnBrokenTextFindsNothing) {
  const int line = PaneLineOf(*shell_, kBrokenText);
  DrawSourcePane(*window_, *shell_, EditorShellTestAccess::SourceLinePoint(*shell_, line, false),
                 false);

  EXPECT_THAT(EditorShellTestAccess::CombinedSourcePreviewElements(*shell_), testing::IsEmpty());
}

TEST_P(EditorShellPaneOffsetsTest, CaretInAStyleRuleFindsItsElements) {
  TextEditor& source = EditorShellTestAccess::Source(*shell_);
  source.setCursorPosition(
      source.getCoordinatesAtByteOffset(PaneRangeOf(*shell_, "fill: red").start));

  const std::optional<StyleFocus> focus = EditorShellTestAccess::StyleFocusAtSourceCursor(*shell_);

  ASSERT_THAT(focus, testing::Ne(std::nullopt));
  EXPECT_THAT(focus->impactedElements, testing::ElementsAre(ElementById(*shell_, "styled")));
}

TEST_P(EditorShellPaneOffsetsTest, GutterDragMovesTheElement) {
  const int from = PaneLineOf(*shell_, kLastRect);
  const int to = PaneLineOf(*shell_, kStyledRect);
  const svg::SVGElement last = ElementById(*shell_, "last");
  const svg::SVGElement styled = ElementById(*shell_, "styled");
  TextEditor& source = EditorShellTestAccess::Source(*shell_);

  DragGutter(*window_, *shell_, from, to);

  using Decoration = TextEditor::SourceStructuralMoveDecoration;
  EXPECT_THAT(source.sourceStructuralMoveDecoration(),
              testing::Optional(testing::AllOf(
                  testing::Field(&Decoration::elementRange, PaneRangeOf(*shell_, kLastRect)),
                  testing::Field(&Decoration::insertionOffset,
                                 PaneRangeOf(*shell_, kStyledRect).start),
                  testing::Field(&Decoration::valid, testing::IsTrue()))));

  DropGutter(*window_, *shell_, to);

  EXPECT_THAT(last.nextSibling(), testing::Optional(styled));
  EXPECT_THAT(EditorShellTestAccess::App(*shell_).selectedElements(), testing::ElementsAre(last));
  EXPECT_LT(PaneRangeOf(*shell_, kLastRect).start, PaneRangeOf(*shell_, kStyledRect).start);
  EXPECT_THAT(source.getText(), testing::HasSubstr(std::string(kBrokenText)));
  EXPECT_THAT(source.getText(),
              testing::Eq(EditorShellTestAccess::App(*shell_).document().paneText()));
  EXPECT_TRUE(EditorShellTestAccess::App(*shell_).document().hasDrafts());
}

TEST_P(EditorShellPaneOffsetsTest, GutterDragOfBrokenTextMovesNothing) {
  TextEditor& source = EditorShellTestAccess::Source(*shell_);
  const std::string before = source.getText();
  const int to = PaneLineOf(*shell_, kMiddleRect);

  DragGutter(*window_, *shell_, PaneLineOf(*shell_, kBrokenText), to);
  EXPECT_THAT(source.sourceStructuralMoveDecoration(), testing::Eq(std::nullopt));
  DropGutter(*window_, *shell_, to);

  EXPECT_THAT(source.getText(), testing::Eq(before));
}

TEST_P(EditorShellPaneOffsetsTest, StyleDecorationsCoverTheirDeclaration) {
  ASSERT_TRUE(WaitForStyleSourceDecorations(*shell_));

  std::vector<std::string> decorated;
  std::vector<std::string> chips;
  for (const TextEditor::SourceStyleDecoration& decoration :
       EditorShellTestAccess::Source(*shell_).sourceStyleDecorations()) {
    decorated.push_back(PaneTextAt(*shell_, decoration.range));
    if (decoration.showChip) {
      chips.push_back(PaneTextAt(*shell_, decoration.chipRange));
    }
  }
  EXPECT_THAT(decorated, testing::Contains(testing::StartsWith("fill: red")));
  EXPECT_THAT(chips, testing::Contains(testing::StartsWith(".a")));
}

TEST_P(EditorShellPaneOffsetsTest, PaintChipShowsItsGradient) {
  EditorShellTestAccess::App(*shell_).setSelection(ElementById(*shell_, "painted"));

  EditorShellTestAccess::ClickFillPaintChip(*shell_);

  EXPECT_THAT(EditorShellTestAccess::Source(*shell_).getSelectedText(), testing::Eq(kPaint));
}

INSTANTIATE_TEST_SUITE_P(BrokenText, EditorShellPaneOffsetsTest,
                         testing::Values(BrokenTextPlace{"InFront", kStyle},
                                         BrokenTextPlace{"Behind", "</svg>"}),
                         [](const testing::TestParamInfo<BrokenTextPlace>& info) {
                           return std::string(info.param.name);
                         });

TEST(EditorShellPaneOffsetsInsideAnElementTest, HighlightIncludesTheBrokenTextOfItsTag) {
  gui::EditorWindow& window = AcquireReusableHiddenWindow();
  if (!window.valid()) {
    GTEST_SKIP() << "GL-backed hidden editor window is unavailable on this host";
  }
  EditorShell shell(window, OptionsWithSource(PaneSvg()));
  ASSERT_TRUE(shell.valid());
  ASSERT_NO_FATAL_FAILURE(TypeBefore(shell, "/>", " broken"));
  ASSERT_TRUE(EditorShellTestAccess::App(shell).document().hasDrafts());

  EditorShellTestAccess::App(shell).setSelection(ElementById(shell, "styled"));
  EXPECT_TRUE(EditorShellTestAccess::HighlightSelectionSourceIfNeeded(shell));

  EXPECT_THAT(EditorShellTestAccess::Source(shell).getSelectedText(),
              testing::Eq(R"(<rect id="styled" class="a" width="30" height="30" broken/>)"));
}

}  // namespace donner::editor
