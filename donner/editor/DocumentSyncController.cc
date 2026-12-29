#include "donner/editor/DocumentSyncController.h"

#include <algorithm>
#include <iterator>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/xml/XMLTokenizer.h"
#include "donner/editor/SelectTool.h"
#include "donner/editor/SourceSync.h"
#include "donner/editor/UndoTimeline.h"
#include "donner/svg/source/SourceView.h"

namespace donner::editor {

namespace {

constexpr float kTextChangeDebounceSeconds = 0.15f;

/// Whether the cursor is in the text of a `<style>` element. This reads only \p source, never the
/// DOM, which the render worker may own. It tokenizes the text instead of using the parsed CSS
/// rules, because a rule that the author has just started must also count.
bool IsCursorInStylesheetText(std::string_view source, std::size_t cursorOffset) {
  bool inStyle = false;
  bool inTag = false;
  bool closingTag = false;
  bool styleTag = false;
  const std::string_view prefix = source.substr(0, std::min(cursorOffset, source.size()));
  xml::Tokenize(prefix, [&](const xml::XMLToken& token) {
    switch (token.type) {
      case xml::XMLTokenType::TagOpen:
        inTag = true;
        closingTag = token.text(prefix).starts_with("</");
        styleTag = false;
        break;
      case xml::XMLTokenType::TagName:
        if (inTag) {
          std::string_view name = token.text(prefix);
          if (const std::size_t colon = name.rfind(':'); colon != std::string_view::npos) {
            name.remove_prefix(colon + 1);
          }
          styleTag = name == "style";
        }
        break;
      case xml::XMLTokenType::TagClose:
        if (inTag && styleTag) {
          inStyle = !closingTag;
        }
        inTag = false;
        break;
      case xml::XMLTokenType::TagSelfClose: inTag = false; break;
      default: break;
    }
  });
  return inStyle && !inTag;
}

struct SourceMirrorEdit {
  std::size_t offset = 0;
  std::size_t removedLength = 0;
  std::string_view replacement;
};

enum class OffsetMappingBias {
  BeforeReplacement,
  AfterReplacement,
};

std::optional<SourceMirrorEdit> BuildSingleSourceMirrorEdit(std::string_view oldSource,
                                                            std::string_view newSource) {
  if (oldSource == newSource) {
    return std::nullopt;
  }

  std::size_t prefixLength = 0;
  const std::size_t commonLimit = std::min(oldSource.size(), newSource.size());
  while (prefixLength < commonLimit && oldSource[prefixLength] == newSource[prefixLength]) {
    ++prefixLength;
  }

  std::size_t suffixLength = 0;
  while (suffixLength < oldSource.size() - prefixLength &&
         suffixLength < newSource.size() - prefixLength &&
         oldSource[oldSource.size() - suffixLength - 1] ==
             newSource[newSource.size() - suffixLength - 1]) {
    ++suffixLength;
  }

  return SourceMirrorEdit{
      .offset = prefixLength,
      .removedLength = oldSource.size() - prefixLength - suffixLength,
      .replacement = newSource.substr(prefixLength, newSource.size() - prefixLength - suffixLength),
  };
}

/// The changes that make \p newSource from \p oldSource, at their places in \p oldSource and in
/// their order. If the changed part has the same number of lines in both, each line is compared
/// alone, so that text between two changed attributes is in none of the changes.
std::vector<SourceMirrorEdit> BuildSourceMirrorEdits(std::string_view oldSource,
                                                     std::string_view newSource) {
  const std::optional<SourceMirrorEdit> whole = BuildSingleSourceMirrorEdit(oldSource, newSource);
  if (!whole.has_value()) {
    return {};
  }
  const std::string_view removed = oldSource.substr(whole->offset, whole->removedLength);
  const std::string_view inserted = whole->replacement;
  if (std::ranges::count(removed, '\n') != std::ranges::count(inserted, '\n')) {
    return {*whole};
  }

  std::vector<SourceMirrorEdit> edits;
  std::size_t oldStart = 0;
  std::size_t newStart = 0;
  while (oldStart <= removed.size()) {
    const std::size_t oldEnd = std::min(removed.find('\n', oldStart), removed.size());
    const std::size_t newEnd = std::min(inserted.find('\n', newStart), inserted.size());
    if (std::optional<SourceMirrorEdit> edit =
            BuildSingleSourceMirrorEdit(removed.substr(oldStart, oldEnd - oldStart),
                                        inserted.substr(newStart, newEnd - newStart))) {
      edit->offset += whole->offset + oldStart;
      edits.push_back(*edit);
    }
    oldStart = oldEnd + 1;
    newStart = newEnd + 1;
  }
  return edits;
}

/// Where the byte at \p offset is after \p edits, which are in the order of their places. If an
/// edit replaced it, this is the end of the new text.
std::size_t MapOffsetThroughSourceMirrorEdits(std::size_t offset,
                                              std::span<const SourceMirrorEdit> edits) {
  std::size_t inserted = 0;
  std::size_t removed = 0;
  for (const SourceMirrorEdit& edit : edits) {
    if (edit.offset + edit.removedLength > offset) {
      return edit.offset < offset ? edit.offset + inserted - removed + edit.replacement.size()
                                  : offset + inserted - removed;
    }
    inserted += edit.replacement.size();
    removed += edit.removedLength;
  }
  return offset + inserted - removed;
}

std::optional<std::size_t> MapOffsetThroughSourceMirrorEdit(std::size_t offset,
                                                            const SourceMirrorEdit& edit,
                                                            OffsetMappingBias bias) {
  const std::size_t editEnd = edit.offset + edit.removedLength;
  if (editEnd < edit.offset) {
    return std::nullopt;
  }

  if (offset < edit.offset) {
    return offset;
  }

  if (offset > editEnd) {
    return offset - edit.removedLength + edit.replacement.size();
  }

  if (offset == edit.offset && bias == OffsetMappingBias::BeforeReplacement) {
    return edit.offset;
  }

  return edit.offset + edit.replacement.size();
}

bool SourceRangeConflictsWithMirrorEdit(std::size_t offset, std::size_t length,
                                        const SourceMirrorEdit& edit) {
  const std::size_t end = offset + length;
  const std::size_t editEnd = edit.offset + edit.removedLength;
  if (end < offset || editEnd < edit.offset) {
    return true;
  }

  if (length == 0) {
    return offset > edit.offset && offset < editEnd;
  }

  if (edit.removedLength == 0) {
    return offset <= edit.offset && edit.offset < end;
  }

  return offset < editEnd && edit.offset < end;
}

/// \p source with the change that leads from \p baselineSource to \p typedText. Returns nullopt if
/// \p source has other text in this place.
std::optional<std::string> MergeTypedText(std::string_view baselineSource,
                                          std::string_view typedText, std::string_view source) {
  std::string merged(source);
  const std::optional<SourceMirrorEdit> typed =
      BuildSingleSourceMirrorEdit(baselineSource, typedText);
  if (!typed.has_value()) {
    return merged;
  }
  const std::vector<SourceMirrorEdit> edits = BuildSourceMirrorEdits(baselineSource, source);
  if (std::ranges::any_of(edits, [&typed](const SourceMirrorEdit& edit) {
        return SourceRangeConflictsWithMirrorEdit(typed->offset, typed->removedLength, edit);
      })) {
    return std::nullopt;
  }
  merged.replace(MapOffsetThroughSourceMirrorEdits(typed->offset, edits), typed->removedLength,
                 typed->replacement);
  return merged;
}

std::optional<std::size_t> MapOffsetByFollowingContext(std::string_view oldSource,
                                                       std::string_view newSource,
                                                       std::size_t offset) {
  if (offset >= oldSource.size()) {
    return std::nullopt;
  }

  constexpr std::size_t kMaxContextLength = 64;
  const std::size_t maxContextLength = std::min(kMaxContextLength, oldSource.size() - offset);
  for (std::size_t contextLength = 1; contextLength <= maxContextLength; ++contextLength) {
    const std::string_view context = oldSource.substr(offset, contextLength);
    const std::size_t firstMatch = newSource.find(context);
    if (firstMatch == std::string_view::npos) {
      continue;
    }

    if (newSource.find(context, firstMatch + 1) == std::string_view::npos) {
      return firstMatch;
    }
  }

  return std::nullopt;
}

std::optional<std::size_t> FindSvgRootCloseTag(std::string_view source) {
  const std::size_t closeOffset = source.rfind("</svg>");
  if (closeOffset == std::string_view::npos) {
    return std::nullopt;
  }
  return closeOffset;
}

bool LooksLikeElementInsertion(std::string_view replacement) {
  const std::size_t firstNonWhitespace = replacement.find_first_not_of(" \t\r\n");
  if (firstNonWhitespace == std::string_view::npos ||
      firstNonWhitespace + 1u >= replacement.size()) {
    return false;
  }

  return replacement[firstNonWhitespace] == '<' && replacement[firstNonWhitespace + 1u] != '/' &&
         replacement[firstNonWhitespace + 1u] != '!' && replacement[firstNonWhitespace + 1u] != '?';
}

std::optional<std::size_t> RemapRootChildInsertionToCurrentCloseTag(std::string_view baselineSource,
                                                                    std::string_view workingText,
                                                                    const SourceMirrorEdit& delta,
                                                                    std::size_t mappedOffset) {
  if (delta.removedLength != 0 || !LooksLikeElementInsertion(delta.replacement)) {
    return std::nullopt;
  }

  const std::optional<std::size_t> baselineCloseOffset = FindSvgRootCloseTag(baselineSource);
  const std::optional<std::size_t> workingCloseOffset = FindSvgRootCloseTag(workingText);
  if (!baselineCloseOffset.has_value() || !workingCloseOffset.has_value() ||
      delta.offset != *baselineCloseOffset || mappedOffset <= *workingCloseOffset) {
    return std::nullopt;
  }

  return *workingCloseOffset;
}

void MarkMirroredDocumentSource(EditorApp& app, std::string_view source,
                                std::string* previousSourceText,
                                std::optional<std::string>* lastWritebackSourceText) {
  previousSourceText->assign(source);
  *lastWritebackSourceText = *previousSourceText;
  app.syncDirtyFromSource(source);
}

bool MirrorDocumentSourceIntoTextEditor(EditorApp& app, TextEditor& textEditor,
                                        std::string* previousSourceText,
                                        std::optional<std::string>* lastWritebackSourceText) {
  if (!app.hasDocument() || !app.document().hasSourceView()) {
    return false;
  }

  const std::string source = app.document().paneText();
  const std::string currentText = textEditor.getText();
  if (currentText != source) {
    if (std::optional<SourceMirrorEdit> edit = BuildSingleSourceMirrorEdit(currentText, source)) {
      textEditor.applyExternalSourceEdit(edit->offset, edit->removedLength, edit->replacement);
    }

    if (textEditor.getText() != source) {
      textEditor.setText(source, /*preserveScroll=*/true);
      textEditor.resetTextChanged();
    }
  }
  MarkMirroredDocumentSource(app, source, previousSourceText, lastWritebackSourceText);
  return true;
}

/// Bring the source of the document into the pane, and keep the typed text that the document does
/// not have yet. If both changed the same text, the typed text stays.
///
/// @param baselineSource Source that the typed text is a change of.
/// @param source New source of the document.
void MirrorSourceAroundTypedText(EditorApp& app, TextEditor& textEditor,
                                 std::string_view baselineSource, std::string_view source,
                                 std::string* previousSourceText,
                                 std::optional<std::string>* lastWritebackSourceText) {
  const std::string typedText = textEditor.getText();
  if (const std::optional<std::string> merged = MergeTypedText(baselineSource, typedText, source)) {
    if (const std::optional<SourceMirrorEdit> edit =
            BuildSingleSourceMirrorEdit(typedText, *merged)) {
      const std::size_t cursor = MapOffsetThroughSourceMirrorEdits(
          textEditor.getByteOffsetAtCoordinates(textEditor.getCursorPosition()),
          BuildSourceMirrorEdits(typedText, *merged));
      textEditor.applyExternalSourceEdit(edit->offset, edit->removedLength, edit->replacement);
      textEditor.setCursorPosition(textEditor.getCoordinatesAtByteOffset(cursor));
    }
  }
  previousSourceText->assign(source);
  lastWritebackSourceText->reset();
  app.syncDirtyFromSource(textEditor.getText());
}

struct MappedSourceDelta {
  std::size_t offset = 0;
  std::size_t removedLength = 0;
};

/// Where \p delta, a change of \p baselineSource, goes in \p workingText, which has local edits.
/// Returns nullopt if a local edit is in the way.
std::optional<MappedSourceDelta> MapDeltaIntoWorkingText(std::string_view baselineSource,
                                                         std::string_view workingText,
                                                         const SourceMirrorEdit& delta) {
  MappedSourceDelta mapped{.offset = delta.offset, .removedLength = delta.removedLength};
  if (const std::optional<SourceMirrorEdit> edit =
          BuildSingleSourceMirrorEdit(baselineSource, workingText)) {
    if (SourceRangeConflictsWithMirrorEdit(delta.offset, delta.removedLength, *edit)) {
      const std::optional<std::size_t> contextOffset =
          delta.removedLength == 0
              ? MapOffsetByFollowingContext(baselineSource, workingText, delta.offset)
              : std::nullopt;
      if (!contextOffset.has_value()) {
        return std::nullopt;
      }
      mapped = MappedSourceDelta{.offset = *contextOffset, .removedLength = 0};
    } else {
      const std::optional<std::size_t> mappedStart = MapOffsetThroughSourceMirrorEdit(
          delta.offset, *edit, OffsetMappingBias::AfterReplacement);
      const std::optional<std::size_t> mappedEnd = MapOffsetThroughSourceMirrorEdit(
          delta.offset + delta.removedLength, *edit, OffsetMappingBias::AfterReplacement);
      if (!mappedStart.has_value() || !mappedEnd.has_value() || *mappedEnd < *mappedStart) {
        return std::nullopt;
      }
      mapped =
          MappedSourceDelta{.offset = *mappedStart, .removedLength = *mappedEnd - *mappedStart};
    }
    mapped.offset =
        RemapRootChildInsertionToCurrentCloseTag(baselineSource, workingText, delta, mapped.offset)
            .value_or(mapped.offset);
  }

  if (mapped.offset > workingText.size() ||
      mapped.removedLength > workingText.size() - mapped.offset) {
    return std::nullopt;
  }
  return mapped;
}

/// Make the changes \p deltas, which one command made in the document, in the pane too.
///
/// @param hasPendingLocalTyping Whether the pane has typed text that the document does not have
///   yet. It stays if a change is in the same place, and the pane then gets none of \p deltas:
///   only a part of them would leave a moved element in the text twice.
/// @param baselineSource Text that the first change was made in. Gets the changes.
/// @param workingText Text of the pane. Gets the changes.
/// @return False if a change does not fit. Nothing is changed then.
bool ReplayDeltasOfCommand(TextEditor& textEditor,
                           std::span<const svg::source::SourceByteDelta> deltas,
                           bool hasPendingLocalTyping, std::string* baselineSource,
                           std::string* workingText) {
  std::string baseline = *baselineSource;
  std::string working = *workingText;
  std::vector<SourceMirrorEdit> paneEdits;
  bool conflict = false;
  for (const svg::source::SourceByteDelta& delta : deltas) {
    const SourceMirrorEdit edit{
        .offset = delta.paneStart,
        .removedLength = delta.oldText.size(),
        .replacement = delta.newText,
    };
    if (edit.offset > baseline.size() ||
        !std::string_view(baseline).substr(edit.offset).starts_with(delta.oldText)) {
      return false;
    }
    if (!conflict) {
      if (const std::optional<MappedSourceDelta> mapped =
              MapDeltaIntoWorkingText(baseline, working, edit)) {
        working.replace(mapped->offset, mapped->removedLength, edit.replacement);
        paneEdits.push_back(SourceMirrorEdit{.offset = mapped->offset,
                                             .removedLength = mapped->removedLength,
                                             .replacement = edit.replacement});
      } else {
        conflict = true;
      }
    }
    baseline.replace(edit.offset, edit.removedLength, edit.replacement);
  }
  if (conflict && !hasPendingLocalTyping) {
    return false;
  }
  *baselineSource = std::move(baseline);
  if (!conflict) {
    for (const SourceMirrorEdit& edit : paneEdits) {
      textEditor.applyExternalSourceEdit(edit.offset, edit.removedLength, edit.replacement);
    }
    *workingText = std::move(working);
  }
  return true;
}

void FinalizeMirroredDeltaText(EditorApp& app, std::string_view source,
                               std::string_view workingText, bool sourceTextRefused,
                               bool hasPendingLocalTyping, std::string* previousSourceText,
                               std::optional<std::string>* lastWritebackSourceText) {
  if (workingText == source) {
    MarkMirroredDocumentSource(app, source, previousSourceText, lastWritebackSourceText);
    return;
  }
  if (!sourceTextRefused && !hasPendingLocalTyping) {
    ApplySourceWriteback(app, workingText, previousSourceText, lastWritebackSourceText);
    return;
  }
  // INVARIANT: The document cannot hold the text in the pane. Keep both; the next change is
  // compared with the source of the document.
  previousSourceText->assign(source);
  if (hasPendingLocalTyping) {
    lastWritebackSourceText->reset();
  } else {
    *lastWritebackSourceText = *previousSourceText;
  }
  app.syncDirtyFromSource(workingText);
}

/// @param commandDeltas Changes of the document, one entry for each command.
/// @param baselineSource Pane text of the document in front of \p commandDeltas.
bool ApplySourceDeltasIntoTextEditor(EditorApp& app, TextEditor& textEditor,
                                     std::span<const SourceDeltasOfCommand> commandDeltas,
                                     bool sourceTextRefused, bool hasPendingLocalTyping,
                                     std::string baselineSource, std::string* previousSourceText,
                                     std::optional<std::string>* lastWritebackSourceText) {
  if (!app.hasDocument() || !app.document().hasSourceView() || commandDeltas.empty()) {
    return false;
  }
  const std::string source = app.document().paneText();
  std::string workingText = textEditor.getText();
  const bool replayed =
      std::ranges::all_of(commandDeltas, [&](const SourceDeltasOfCommand& deltas) {
        return ReplayDeltasOfCommand(textEditor, deltas, hasPendingLocalTyping, &baselineSource,
                                     &workingText);
      });
  if (replayed && baselineSource == source) {
    FinalizeMirroredDeltaText(app, source, workingText, sourceTextRefused, hasPendingLocalTyping,
                              previousSourceText, lastWritebackSourceText);
    return true;
  }
  // INVARIANT: Replace the text of the pane only if the document had all of it.
  if (!hasPendingLocalTyping && workingText == baselineSource) {
    return MirrorDocumentSourceIntoTextEditor(app, textEditor, previousSourceText,
                                              lastWritebackSourceText);
  }
  MirrorSourceAroundTypedText(app, textEditor, baselineSource, source, previousSourceText,
                              lastWritebackSourceText);
  return true;
}

}  // namespace

DocumentSyncController::DocumentSyncController(std::string initialSource)
    : previousSourceText_(std::move(initialSource)), documentPaneText_(previousSourceText_) {}

void DocumentSyncController::resetForLoadedDocument(const std::string& source) {
  previousSourceText_ = source;
  lastWritebackSourceText_.reset();
  pendingSourceEditIntents_.clear();
  sourceDiagnostics_ = {};
  lastSyncedDiagnosticsRevision_ = std::numeric_limits<std::uint64_t>::max();
  sourceTextRefused_ = false;
  documentPaneText_ = source;
  textChangePending_ = false;
  textDispatchThrottled_ = false;
  stylesheetEditBurst_ = false;
  textChangeIdleTimer_ = 0.0f;
  activeTypingUndoRevision_.reset();
}

void DocumentSyncController::syncParseErrorMarkers(EditorApp& app, TextEditor& textEditor) {
  const std::uint64_t revision = app.document().parseDiagnosticsRevision();
  if (revision == lastSyncedDiagnosticsRevision_) {
    return;
  }

  sourceDiagnostics_ = BuildSourceDiagnosticSnapshot(app.document().parseDiagnostics(),
                                                     textEditor.getText(), revision);
  lastSyncedDiagnosticsRevision_ = revision;
  textEditor.setSourceDiagnostics(sourceDiagnostics_.diagnostics);

  TextEditor::ErrorMarkers markers;
  for (const SourceDiagnostic& diagnostic : sourceDiagnostics_.diagnostics) {
    if (diagnostic.severity != DiagnosticSeverity::Error) {
      continue;
    }

    std::string& message = markers[static_cast<int>(diagnostic.line)];
    if (!message.empty()) {
      message += '\n';
    }
    message += diagnostic.message;
  }
  textEditor.setErrorMarkers(markers);
}

bool DocumentSyncController::mirrorSourceDeltas(
    EditorApp& app, TextEditor& textEditor,
    std::span<const svg::source::SourceByteDelta> sourceDeltas) {
  if (sourceDeltas.empty()) {
    return false;
  }
  const SourceDeltasOfCommand deltas(sourceDeltas.begin(), sourceDeltas.end());
  return mirrorDeltasOfCommands(app, textEditor, std::span(&deltas, 1));
}

bool DocumentSyncController::mirrorDeltasOfCommands(
    EditorApp& app, TextEditor& textEditor, std::span<const SourceDeltasOfCommand> commandDeltas) {
  const bool hasTypedText = textChangePending_ || textEditor.isTextChanged();
  const bool mirrored = ApplySourceDeltasIntoTextEditor(
      app, textEditor, commandDeltas, sourceTextRefused_, hasTypedText, documentPaneText_,
      &previousSourceText_, &lastWritebackSourceText_);
  if (mirrored) {
    finishMirror(app, textEditor, hasTypedText);
  }
  return mirrored;
}

bool DocumentSyncController::mirrorWholeSource(EditorApp& app, TextEditor& textEditor) {
  if (!app.hasDocument() || !app.document().hasSourceView()) {
    return false;
  }
  // INVARIANT: Replace the text of the pane only if the document had all of it.
  const bool hasTypedText = textChangePending_ || textEditor.isTextChanged() ||
                            textEditor.getText() != documentPaneText_;
  if (hasTypedText) {
    MirrorSourceAroundTypedText(app, textEditor, documentPaneText_, app.document().paneText(),
                                &previousSourceText_, &lastWritebackSourceText_);
  } else {
    (void)MirrorDocumentSourceIntoTextEditor(app, textEditor, &previousSourceText_,
                                             &lastWritebackSourceText_);
  }
  finishMirror(app, textEditor, hasTypedText);
  return true;
}

void DocumentSyncController::finishMirror(EditorApp& app, TextEditor& textEditor,
                                          bool hasTypedText) {
  documentPaneText_ = app.document().paneText();
  const bool documentLacksText = textEditor.getText() != documentPaneText_;
  if (hasTypedText || documentLacksText) {
    // INVARIANT: Drop the intents. Their offsets do not fit the text any more. The typed text goes
    // to the document as the difference to its source, after the pause that it waits for.
    pendingSourceEditIntents_.clear();
    (void)textEditor.takePendingSourceEditIntents();
  }
  if (documentLacksText) {
    textChangePending_ = true;
    textDispatchThrottled_ = true;
  }
  if (sourceTextRefused_ && app.document().sourceView().hasLimitError()) {
    previousSourceText_ = std::string(app.document().sourceText());
    lastWritebackSourceText_.reset();
  } else {
    forgetRefusedTextIfReplaced(app, textEditor);
  }
}

void DocumentSyncController::forgetRefusedTextIfReplaced(EditorApp& app,
                                                         const TextEditor& textEditor) {
  if (sourceTextRefused_ && textEditor.getText() == previousSourceText_) {
    if (app.hasDocument()) {
      // INVARIANT: No limit refuses text now, so this clears the error and drops no draft.
      app.document().discardRefusedEditDiagnostic();
    }
    sourceTextRefused_ = false;
  }
}

namespace {

bool CanCoalesceTypingChange(const UndoTextChange& change) {
  const bool pureInsert = change.oldBytes.empty() && !change.newBytes.empty() &&
                          change.newBytes.find_first_of(" \t\r\n") == std::string::npos;
  const bool pureDelete = change.newBytes.empty() && !change.oldBytes.empty() &&
                          change.oldBytes.find_first_of(" \t\r\n") == std::string::npos;
  return pureInsert || pureDelete;
}

void RecordSourceUndoChange(EditorApp& app, const UndoTextChange& change,
                            std::optional<std::size_t> cursorOffset, bool allowCoalesce,
                            std::optional<std::uint64_t>* activeTypingUndoRevision) {
  app.divideOpenUndoSteps(std::span(&change, 1));
  const std::size_t afterCursor = cursorOffset.value_or(change.offset + change.newBytes.size());
  const bool canCoalesce = allowCoalesce && CanCoalesceTypingChange(change);
  if (canCoalesce && activeTypingUndoRevision->has_value() &&
      app.undoTimeline().revision() == **activeTypingUndoRevision &&
      app.undoTimeline().appendToLatestSourceEntry(change, afterCursor)) {
    *activeTypingUndoRevision = app.undoTimeline().revision();
    return;
  }
  UndoStep step;
  step.origin = UndoOrigin::Source;
  step.cursorBefore = change.offset + change.oldBytes.size();
  step.cursorAfter = afterCursor;
  step.changes.push_back(change);
  app.undoTimeline().record("Edit source", std::move(step));
  if (canCoalesce) {
    *activeTypingUndoRevision = app.undoTimeline().revision();
  } else {
    activeTypingUndoRevision->reset();
  }
}

std::string PaneBaselineForDispatch(const EditorApp& app, bool wasRefused,
                                    const std::string& beforeText) {
  const bool hasView = app.hasDocument() && app.document().hasSourceView();
  if (hasView && (wasRefused || app.document().hasDrafts())) {
    return app.document().paneText();
  }
  return beforeText;
}

bool HasPendingCanvasOrUnmirroredDeltas(const EditorApp& app) {
  return app.hasDocument() && (app.document().hasPendingMutations() || app.hasWaitingUndoSteps() ||
                               app.document().hasUnmirroredSourceDeltas());
}

/// Drop the text that a limit refused, if the pane has the text \p previousSourceText from before
/// it again.
///
/// @return False if the document still has to take \p newSource, as a change of
///   \p previousSourceText.
bool TryResolveRefusedRevert(EditorApp& app, std::string_view newSource,
                             std::string_view beforePaneText,
                             std::optional<std::size_t> cursorOffset,
                             std::string* previousSourceText, bool* sourceTextRefused,
                             std::optional<std::uint64_t>* activeTypingUndoRevision) {
  if (newSource != *previousSourceText) {
    return false;
  }
  if (app.hasDocument()) {
    app.document().discardRefusedEditDiagnostic();
    // INVARIANT: Compare the text with the document, which can differ from the text before the
    // refusal. A draft that the refused text touched is gone with it.
    if (std::string paneText = app.document().paneText(); paneText != newSource) {
      *previousSourceText = std::move(paneText);
      return false;
    }
  }
  *sourceTextRefused = false;
  if (const std::optional<UndoTextChange> change =
          computeMinimalUndoTextChange(beforePaneText, newSource)) {
    RecordSourceUndoChange(app, *change, cursorOffset, /*allowCoalesce=*/false,
                           activeTypingUndoRevision);
  }
  return true;
}

void RecordDispatchedSourceUndo(EditorApp& app, const DispatchSourceTextChangeResult& result,
                                bool wasRefused, std::string_view beforePaneText,
                                std::string_view beforeText, std::string_view newSource,
                                std::string_view previousSourceText,
                                std::optional<std::size_t> cursorOffset,
                                std::optional<std::uint64_t>* activeTypingUndoRevision) {
  const std::string_view undoBefore =
      (wasRefused || result.refusedAtLimit) ? beforePaneText : beforeText;
  const std::string_view undoAfter = result.refusedAtLimit ? newSource : previousSourceText;
  if (result.skippedSelfWriteback || undoAfter == undoBefore) {
    return;
  }
  if (const std::optional<UndoTextChange> change =
          computeMinimalUndoTextChange(undoBefore, undoAfter)) {
    RecordSourceUndoChange(app, *change, cursorOffset, /*allowCoalesce=*/true,
                           activeTypingUndoRevision);
  }
}

}  // namespace

void DocumentSyncController::dispatchTextChange(EditorApp& app, std::string_view newSource,
                                                std::optional<std::size_t> cursorOffset,
                                                bool whileTyping) {
  const bool wasRefused = sourceTextRefused_;
  const std::string beforeText = previousSourceText_;
  const std::string beforePaneText = PaneBaselineForDispatch(app, wasRefused, beforeText);
  std::vector<SourceEditIntent> intents = std::exchange(pendingSourceEditIntents_, {});
  if (wasRefused) {
    // INVARIANT: Drop the intents. The pane also holds edits that the document refused, so their
    // offsets do not fit its source.
    intents.clear();
    lastWritebackSourceText_.reset();
    if (TryResolveRefusedRevert(app, newSource, beforePaneText, cursorOffset, &previousSourceText_,
                                &sourceTextRefused_, &activeTypingUndoRevision_)) {
      documentPaneText_ = previousSourceText_;
      return;
    }
  }
  const DispatchSourceTextChangeResult result =
      intents.empty() ? DispatchSourceTextChange(app, newSource, &previousSourceText_,
                                                 &lastWritebackSourceText_, whileTyping)
                      : DispatchSourceEditIntents(app, intents, newSource, &previousSourceText_,
                                                  &lastWritebackSourceText_, whileTyping);
  sourceTextRefused_ = result.refusedAtLimit;
  RecordDispatchedSourceUndo(app, result, wasRefused, beforePaneText, beforeText, newSource,
                             previousSourceText_, cursorOffset, &activeTypingUndoRevision_);
  // INVARIANT: Read the text from the document, which may not have taken all of the pane.
  const bool hasView = app.hasDocument() && app.document().hasSourceView();
  documentPaneText_ = hasView ? app.document().paneText() : std::string(newSource);
}

void DocumentSyncController::retryDeferredDrafts(EditorApp& app) {
  if (RetryDeferredDrafts(app) && sourceTextRefused_ &&
      !app.document().sourceView().hasLimitError()) {
    previousSourceText_ = app.document().paneText();
    sourceTextRefused_ = false;
  }
}

void DocumentSyncController::flushPendingTextEdits(EditorApp& app, TextEditor& textEditor) {
  if (!textEditor.isTextChanged() && !textChangePending_) {
    retryDeferredDrafts(app);
    textDispatchThrottled_ = false;
    stylesheetEditBurst_ = false;
    textChangeIdleTimer_ = 0.0f;
    activeTypingUndoRevision_.reset();
    return;
  }
  mirrorCanvasEditsBeforeDispatch(app, textEditor);
  const std::string newSource = textEditor.getText();
  if (textEditor.isTextChanged()) {
    std::vector<SourceEditIntent> editIntents = textEditor.takePendingSourceEditIntents();
    pendingSourceEditIntents_.insert(pendingSourceEditIntents_.end(),
                                     std::make_move_iterator(editIntents.begin()),
                                     std::make_move_iterator(editIntents.end()));
    textEditor.resetTextChanged();
  }
  const std::size_t cursorOffset =
      textEditor.getByteOffsetAtCoordinates(textEditor.getCursorPosition());
  app.syncDirtyFromSource(newSource);
  dispatchTextChange(app, newSource, cursorOffset, /*whileTyping=*/false);
  retryDeferredDrafts(app);
  textChangePending_ = false;
  textDispatchThrottled_ = false;
  stylesheetEditBurst_ = false;
  textChangeIdleTimer_ = 0.0f;
  activeTypingUndoRevision_.reset();
}

void DocumentSyncController::handleTextEdits(EditorApp& app, TextEditor& textEditor,
                                             float deltaSeconds) {
  if (!textEditor.isTextChanged()) {
    if (textDispatchThrottled_) {
      textChangeIdleTimer_ += deltaSeconds;
      if (textChangeIdleTimer_ >= kTextChangeDebounceSeconds) {
        flushPendingTextEdits(app, textEditor);
      }
    }
    return;
  }
  const std::string newSource = textEditor.getText();
  std::vector<SourceEditIntent> editIntents = textEditor.takePendingSourceEditIntents();
  const std::size_t cursorOffset =
      textEditor.getByteOffsetAtCoordinates(textEditor.getCursorPosition());
  const bool stylesheetEdit =
      stylesheetEditBurst_ || IsCursorInStylesheetText(newSource, cursorOffset);
  pendingSourceEditIntents_.insert(pendingSourceEditIntents_.end(),
                                   std::make_move_iterator(editIntents.begin()),
                                   std::make_move_iterator(editIntents.end()));
  app.syncDirtyFromSource(newSource);
  textEditor.resetTextChanged();
  const bool whileTyping = deltaSeconds < kTextChangeDebounceSeconds;
  const bool dispatchNow = !textDispatchThrottled_ || stylesheetEdit || !whileTyping;
  if (dispatchNow) {
    // INVARIANT: Mark the typed text as waiting until the document has it, or a canvas edit would
    // replace it in the pane.
    textChangePending_ = true;
    if (mirrorCanvasEditsBeforeDispatch(app, textEditor)) {
      dispatchTextChange(app, textEditor.getText(),
                         textEditor.getByteOffsetAtCoordinates(textEditor.getCursorPosition()),
                         whileTyping);
    } else {
      dispatchTextChange(app, newSource, cursorOffset, whileTyping);
    }
    if (!whileTyping) {
      retryDeferredDrafts(app);
    }
    textDispatchThrottled_ = true;
    textChangePending_ = false;
    stylesheetEditBurst_ = stylesheetEdit;
  } else {
    textChangePending_ = true;
  }
  textChangeIdleTimer_ = 0.0f;
}

std::optional<float> DocumentSyncController::nextTextSyncWakeSeconds() const {
  if (!textDispatchThrottled_) {
    return std::nullopt;
  }

  return std::max(0.0f, kTextChangeDebounceSeconds - textChangeIdleTimer_);
}

bool DocumentSyncController::mirrorCanvasEditsBeforeDispatch(EditorApp& app,
                                                             TextEditor& textEditor) {
  if (!HasPendingCanvasOrUnmirroredDeltas(app)) {
    return false;
  }
  (void)app.flushFrame();
  return mirrorUnmirroredDeltas(app, textEditor);
}

bool DocumentSyncController::mirrorUnmirroredDeltas(EditorApp& app, TextEditor& textEditor) {
  const std::optional<std::vector<SourceDeltasOfCommand>> commandDeltas =
      app.document().takeUnmirroredSourceDeltas();
  // INVARIANT: Compare the whole source here. The document dropped its deltas because there were
  // too many, so nothing else brings those edits to the pane.
  if (!commandDeltas.has_value()) {
    return mirrorWholeSource(app, textEditor);
  }
  return !commandDeltas->empty() && (mirrorDeltasOfCommands(app, textEditor, *commandDeltas) ||
                                     mirrorWholeSource(app, textEditor));
}

void DocumentSyncController::applyPendingWritebacks(EditorApp& app, SelectTool& selectTool,
                                                    TextEditor& textEditor) {
  if (const auto completed = selectTool.consumeCompletedDragWriteback();
      completed.has_value() && app.document().hasPendingMutations()) {
    (void)app.flushFrame();
  }

  if (!sourceTextRefused_ && app.hasDocument() && app.document().hasSourceView() &&
      app.document().sourceView().hasLimitError()) {
    sourceTextRefused_ = true;
    previousSourceText_ = std::string(app.document().sourceText());
  }

  const AsyncSVGDocument::FlushResult& lastFlush = app.document().lastFlushResult();
  if (lastFlush.forceWholeSourceMirror) {
    const bool hasTypedText = textChangePending_ || textEditor.isTextChanged();
    (void)app.document().takeUnmirroredSourceDeltas();
    (void)mirrorWholeSource(app, textEditor);
    if (lastFlush.undoCursorAfter.has_value() && !hasTypedText) {
      textEditor.setCursorPosition(
          textEditor.getCoordinatesAtByteOffset(*lastFlush.undoCursorAfter));
    }
    return;
  }

  // INVARIANT: Take every delta since the last mirror, not only those of the last flush. Tools
  // flush their own edits, and any later flush resets lastFlushResult() before this runs.
  (void)mirrorUnmirroredDeltas(app, textEditor);
}

}  // namespace donner::editor
