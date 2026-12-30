#pragma once
/// @file
///
/// Helpers for keeping the source pane, command queue, and DOM parse state
/// in sync when editor-owned code writes bytes back into the text buffer.

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "donner/editor/EditorApp.h"
#include "donner/editor/SourceEditIntent.h"
#include "donner/svg/source/SourceView.h"

namespace donner::editor {

/// Outcome from dispatching a source-pane text change.
struct DispatchSourceTextChangeResult {
  /// True when the change was applied to the live document or queued as an editor command.
  bool dispatchedMutation = false;

  /// True when the change matched the editor's most recent self-initiated
  /// writeback and was intentionally ignored to avoid a feedback loop.
  bool skippedSelfWriteback = false;

  /// True when a limit of the document refused the change. The document keeps its last source, the
  /// reason is its parse error, and `previousSourceText` is that source instead of the new text.
  /// The next change has to be passed as an edit of `previousSourceText`.
  bool refusedAtLimit = false;
};

/// Make the document take source text that the editor itself wrote into the source pane.
///
/// Edits that already changed the document change nothing here. The rest reaches the document as
/// one edit, and the document stays the same object.
///
/// Updates both source baselines, so that later edits are compared with the new text and
/// \ref DispatchSourceTextChange passes over the change signal of the pane for the same bytes.
///
/// @param app Active editor document owner.
/// @param newSource Text in the source pane.
/// @param previousSourceText Set to \p newSource.
/// @param lastWritebackSourceText Set to \p newSource.
void ApplySourceWriteback(EditorApp& app, std::string_view newSource,
                          std::string* previousSourceText,
                          std::optional<std::string>* lastWritebackSourceText);

/// Make the document take the text of the source pane.
///
/// The change is one edit of the pane text of the document, which stays the same object. Text that
/// is not valid stays a draft. If there is no document yet, the text is opened with the next flush.
/// A change that \ref ApplySourceWriteback made is skipped.
///
/// @param app Active editor document owner.
/// @param newSource Text in the source pane.
/// @param previousSourceText Text at the last call, which gets \p newSource if the document takes
///   it.
/// @param lastWritebackSourceText Text of the last \ref ApplySourceWriteback. Gets reset.
/// @param whileTyping Whether other drafts and a read of the whole text wait for a pause. Call
///   \ref RetryDeferredDrafts then.
DispatchSourceTextChangeResult DispatchSourceTextChange(
    EditorApp& app, std::string_view newSource, std::string* previousSourceText,
    std::optional<std::string>* lastWritebackSourceText, bool whileTyping = false);

/// As \ref DispatchSourceTextChange, with the edits that led to the text. The document gets each
/// one at its place, and then what they leave of the change.
///
/// @param app Active editor document owner.
/// @param intents Edits of the pane text, each of the text after the ones before.
/// @param newSource Text in the source pane.
/// @param previousSourceText As for \ref DispatchSourceTextChange. If a limit refuses the change,
/// it
///   gets the edits in front of the refused one.
/// @param lastWritebackSourceText As for \ref DispatchSourceTextChange.
/// @param whileTyping As for \ref DispatchSourceTextChange.
DispatchSourceTextChangeResult DispatchSourceEditIntents(
    EditorApp& app, const std::vector<SourceEditIntent>& intents, std::string_view newSource,
    std::string* previousSourceText, std::optional<std::string>* lastWritebackSourceText,
    bool whileTyping = false);

/// Read the drafts that edits left while the user typed, with the whole text if needed. Costs
/// nothing if there are none.
///
/// @return True if there were some. The document may have taken them.
bool RetryDeferredDrafts(EditorApp& app);

/// Commit a revision-bound structured source command before mirroring its delta into the editor.
/// @param app Active editor document owner.
/// @param edit Planned byte edit of the pane text. If the document cannot take it, the pane text
///   does not change.
/// @param sourceVersion Expected document-source revision.
/// @return The authoritative document delta if the command was applied.
std::optional<svg::source::SourceByteDelta> CommitStructuredSourceEdit(EditorApp& app,
                                                                       const SourceEditIntent& edit,
                                                                       std::uint64_t sourceVersion);

/// Commit an ordered batch of non-overlapping structured source edits against the current document.
///
/// Each edit changes the live DOM on its own, so a move does not read the elements between its two
/// places. If the document cannot take one of the edits, all of them are taken back. Broken text in
/// the pane stays as it is.
///
/// @param app Active editor document owner.
/// @param edits Non-overlapping byte edits of the pane text before the batch, in ascending order.
/// @param sourceVersion Expected initial document-source revision.
/// @return Authoritative document deltas in application order, or std::nullopt on failure.
std::optional<std::vector<svg::source::SourceByteDelta>> CommitStructuredSourceEdits(
    EditorApp& app, std::span<const SourceEditIntent> edits, std::uint64_t sourceVersion);

}  // namespace donner::editor
