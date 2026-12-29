#pragma once
/// @file

#include <limits>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "donner/base/ParseDiagnostic.h"
#include "donner/editor/EditorApp.h"
#include "donner/editor/SourceDiagnostics.h"
#include "donner/editor/SourceEditIntent.h"
#include "donner/editor/TextEditor.h"
#include "donner/svg/source/SourceView.h"

namespace donner::editor {

class SelectTool;

/// Owns source-pane debounce, parse-error markers, and XML-owned source view mirroring.
class DocumentSyncController {
public:
  /// Initialize source synchronization from the displayed source.
  /// @param initialSource Initial source text owned by the controller.
  explicit DocumentSyncController(std::string initialSource);

  /// Reset pending synchronization state after a document replacement.
  /// @param source Source text of the newly loaded document.
  void resetForLoadedDocument(const std::string& source);

  /// Refresh source diagnostics and editor markers from the application parse state.
  /// @param app Application containing the current document and diagnostics.
  /// @param textEditor Source editor receiving diagnostic markers.
  void syncParseErrorMarkers(EditorApp& app, TextEditor& textEditor);
  /// Diagnostics normalized for the current source buffer and parse revision.
  [[nodiscard]] const SourceDiagnosticSnapshot& sourceDiagnostics() const {
    return sourceDiagnostics_;
  }
  /**
   * Bring changes of the document's source into the source pane.
   *
   * Use this when a canvas/DOM operation already changed the document. The controller makes the
   * changes in \p textEditor without a text change of the user. If they do not fit its text, it
   * compares the whole source instead. Typed text that the document does not have yet stays.
   *
   * @param app Editor app that holds the document.
   * @param textEditor Source pane to update.
   * @param sourceDeltas Changes of the source, in the order in which they were made. If typed text
   *   is in the place of one of them, the pane gets none.
   * @return True if the source pane shows the source of the document and the typed text.
   */
  bool mirrorSourceDeltas(EditorApp& app, TextEditor& textEditor,
                          std::span<const svg::source::SourceByteDelta> sourceDeltas);

  /// Observe source edits and dispatch eligible document updates through the debounce policy.
  /// @param app Application receiving source changes.
  /// @param textEditor Source editor containing the current text.
  /// @param deltaSeconds Elapsed frame time used by pending-edit timers. If it is at least the
  ///   debounce time, all text is dispatched now. Callers that need that pass one second.
  void handleTextEdits(EditorApp& app, TextEditor& textEditor, float deltaSeconds);

  /// Flush any throttled source-pane edits immediately into the document and undo timeline, and
  /// read text that stayed a draft while the user typed.
  /// Call before a canvas mutation or undo/redo so chronological history order is preserved.
  void flushPendingTextEdits(EditorApp& app, TextEditor& textEditor);

  /// Return the pending source-text sync wake interval, if a throttled edit is waiting.
  [[nodiscard]] std::optional<float> nextTextSyncWakeSeconds() const;

  /// Apply queued document-to-source changes when document access permits.
  /// @param app Application containing completed mutations.
  /// @param selectTool Selection tool whose completed writeback latch is drained.
  /// @param textEditor Source pane to synchronize.
  void applyPendingWritebacks(EditorApp& app, SelectTool& selectTool, TextEditor& textEditor);
  /// True when `applyPendingWritebacks` or throttled source typing still has queued work.
  [[nodiscard]] bool hasPendingWritebacks() const { return hasPendingSourceTextSync(); }

  /// True while text typed in the source pane is held back by the typing throttle and has not
  /// been dispatched to the document yet.
  [[nodiscard]] bool hasPendingSourceTextSync() const {
    return !pendingSourceEditIntents_.empty() || textChangePending_;
  }

  /// True while the pane holds text that the document refused at a limit.
  [[nodiscard]] bool hasRefusedSourceText() const { return sourceTextRefused_; }

private:
  /// Apply the text of the source pane to the document and record a source-origin undo step.
  /// @param app Application that holds the document.
  /// @param newSource All of the text in the pane.
  /// @param cursorOffset Cursor byte offset after the edit, if known.
  /// @param whileTyping Whether other drafts and a read of the whole text wait for a pause.
  void dispatchTextChange(EditorApp& app, std::string_view newSource,
                          std::optional<std::size_t> cursorOffset, bool whileTyping);

  /// Read the drafts that waited for a pause.
  /// @param app Application that holds the document.
  void retryDeferredDrafts(EditorApp& app);

  /// Compare the text in the pane with the source of the document, and take the source. Typed text
  /// that the document does not have yet stays.
  /// @param app Application that holds the document.
  /// @param textEditor Source pane to synchronize.
  /// @return False if there is no document with a source.
  bool mirrorWholeSource(EditorApp& app, TextEditor& textEditor);

  /// \ref mirrorSourceDeltas for several commands. If typed text is in the place of one change, the
  /// pane gets no change of the same command, but the changes of the others.
  /// @param app Application that holds the document.
  /// @param textEditor Source pane to synchronize.
  /// @param commandDeltas Changes of the source, one entry for each command.
  /// @return True if the source pane shows the source of the document and the typed text.
  bool mirrorDeltasOfCommands(EditorApp& app, TextEditor& textEditor,
                              std::span<const SourceDeltasOfCommand> commandDeltas);

  /// Bring the changes of the source since the last call into the pane. If there were too many to
  /// keep, compare the whole source instead.
  /// @param app Application that holds the document.
  /// @param textEditor Source pane to synchronize.
  /// @return True if there were changes.
  bool mirrorUnmirroredDeltas(EditorApp& app, TextEditor& textEditor);

  /// Apply the canvas edits that wait, and show them in the pane, before the typed text goes to the
  /// document.
  /// @param app Application that holds the document.
  /// @param textEditor Source pane with typed text that is marked as waiting.
  /// @return True if there were changes of the source.
  bool mirrorCanvasEditsBeforeDispatch(EditorApp& app, TextEditor& textEditor);

  /// Update the state after the pane took the source of the document.
  /// @param app Application that holds the document.
  /// @param textEditor Source pane.
  /// @param hasTypedText Whether the pane had typed text that the document does not have yet.
  void finishMirror(EditorApp& app, TextEditor& textEditor, bool hasTypedText);

  /// Clear the error of a refused change once the pane holds the source of the document again.
  /// @param app Application that holds the document.
  /// @param textEditor Source pane.
  void forgetRefusedTextIfReplaced(EditorApp& app, const TextEditor& textEditor);

  /// Pane text of the document when the pane last took it or gave it text. Text in the pane that
  /// differs from it was typed later, or refused.
  [[nodiscard]] const std::string& paneBaseline() const {
    return sourceTextRefused_ ? refusedPaneBaseline_ : previousSourceText_;
  }

  std::string previousSourceText_;
  std::optional<std::string> lastWritebackSourceText_;
  std::vector<SourceEditIntent> pendingSourceEditIntents_;

  SourceDiagnosticSnapshot sourceDiagnostics_;
  std::uint64_t lastSyncedDiagnosticsRevision_ = std::numeric_limits<std::uint64_t>::max();

  /// The pane holds text that the document refused at a limit; `previousSourceText_` is the source
  /// of the document.
  bool sourceTextRefused_ = false;
  /// While \ref sourceTextRefused_ is set: the pane text of the document when the pane last took it
  /// or gave it text. It has the drafts too, unlike `previousSourceText_`.
  std::string refusedPaneBaseline_;
  bool textChangePending_ = false;
  bool textDispatchThrottled_ = false;
  /// Continue dispatching each keystroke through a stylesheet edit burst, even if an
  /// intermediate CSS value is incomplete and cannot currently resolve to a style rule.
  bool stylesheetEditBurst_ = false;
  float textChangeIdleTimer_ = 0.0f;
  /// Undo timeline revision of the active source typing burst, for coalescing keystrokes within
  /// one debounce window into a single undo entry.
  std::optional<std::uint64_t> activeTypingUndoRevision_;
};

}  // namespace donner::editor
