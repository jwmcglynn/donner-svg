#include "donner/editor/SourceSync.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

#include "donner/base/FileOffset.h"
#include "donner/base/ParseResult.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/editor/EditorCommand.h"
#include "donner/editor/EditorParseOptions.h"
#include "donner/svg/parser/SVGParser.h"
#include "donner/svg/source/SourceView.h"

namespace donner::editor {

namespace {

struct SourceTextEdit {
  std::size_t offset = 0;
  std::size_t removedLength = 0;
  std::string_view replacement;
};

/// What the document did with an edit of the source pane.
enum class PaneEditOutcome {
  Taken,           ///< The pane text of the document has the edit, maybe as a draft.
  RefusedAtLimit,  ///< A limit of the document refused the edit.
  Locked,          ///< This thread reads the document, so it cannot change now.
};

struct SelectionRemapTarget {
  svg::SVGElement element;
  std::optional<std::size_t> paneOpeningOffset;
  std::optional<std::string> elementId;
  xml::XMLQualifiedName tagName;
};

std::vector<SelectionRemapTarget> CaptureSelectionRemapTargets(const EditorApp& app) {
  std::vector<SelectionRemapTarget> targets;
  if (!app.hasDocument() || !app.document().hasSourceView()) {
    return targets;
  }
  const svg::source::SourceView& view = app.document().sourceView();
  targets.reserve(app.selectedElements().size());
  for (const svg::SVGElement& element : app.selectedElements()) {
    SelectionRemapTarget target{.element = element, .tagName = element.tagName()};
    if (const RcString id = element.id(); !id.empty()) {
      target.elementId = std::string(id.str());
    }
    if (const std::optional<SourceRange> open = view.openingTagRange(element);
        open.has_value() && open->start.offset.has_value()) {
      target.paneOpeningOffset = view.documentToPaneOffset(*open->start.offset);
    }
    targets.push_back(std::move(target));
  }
  return targets;
}

bool DocumentContainsElement(svg::SVGDocument& document, const svg::SVGElement& target) {
  return document.withReadAccess([&document, &target](svg::DocumentReadAccess&) {
    std::vector<svg::SVGElement> stack;
    stack.push_back(document.svgElement());
    while (!stack.empty()) {
      svg::SVGElement current = stack.back();
      stack.pop_back();
      if (current == target) {
        return true;
      }

      for (std::optional<svg::SVGElement> child = current.firstChild(); child.has_value();
           child = child->nextSibling()) {
        stack.push_back(*child);
      }
    }

    return false;
  });
}

std::optional<svg::SVGElement> ResolveSelectionTargetById(svg::SVGDocument& document,
                                                          const SelectionRemapTarget& target) {
  return document.withReadAccess(
      [&document, &target](svg::DocumentReadAccess&) -> std::optional<svg::SVGElement> {
        if (!target.elementId.has_value()) {
          return std::nullopt;
        }

        std::vector<svg::SVGElement> stack;
        stack.push_back(document.svgElement());
        while (!stack.empty()) {
          svg::SVGElement current = stack.back();
          stack.pop_back();
          if (current.tagName() == target.tagName && current.id() == *target.elementId) {
            return current;
          }

          for (std::optional<svg::SVGElement> child = current.firstChild(); child.has_value();
               child = child->nextSibling()) {
            stack.push_back(*child);
          }
        }

        return std::nullopt;
      });
}

void RemapSelectionAfterStructuredSourceEdit(EditorApp& app,
                                             const std::vector<SelectionRemapTarget>& targets) {
  if (targets.empty() && app.selectedElements().empty()) {
    return;
  }

  std::vector<svg::SVGElement> remappedSelection;
  remappedSelection.reserve(targets.size());
  for (const SelectionRemapTarget& target : targets) {
    svg::SVGDocument& document = app.document().document();
    if (DocumentContainsElement(document, target.element)) {
      remappedSelection.push_back(target.element);
      continue;
    }

    std::optional<svg::SVGElement> element;
    if (target.elementId.has_value()) {
      element = ResolveSelectionTargetById(document, target);
    } else if (target.paneOpeningOffset.has_value() && app.document().hasSourceView()) {
      element = app.document().sourceView().elementAtPaneOpeningOffset(*target.paneOpeningOffset);
    }

    if (element.has_value()) {
      remappedSelection.push_back(*element);
    }
  }

  app.setSelection(std::move(remappedSelection));
}

std::optional<SourceTextEdit> BuildSingleSourceTextEdit(std::string_view oldSource,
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

  return SourceTextEdit{
      .offset = prefixLength,
      .removedLength = oldSource.size() - prefixLength - suffixLength,
      .replacement = newSource.substr(prefixLength, newSource.size() - prefixLength - suffixLength),
  };
}

/// Make one edit of the pane text in the document.
///
/// @param app Active editor document owner.
/// @param edit Edit of the pane text of the document.
/// @param whileTyping Whether other drafts and a read of the whole text wait for a pause.
PaneEditOutcome ApplyPaneEdit(EditorApp& app, const SourceTextEdit& edit, bool whileTyping) {
  const std::vector<SelectionRemapTarget> selectionTargets = CaptureSelectionRemapTargets(app);
  const std::uint64_t versionBefore = app.document().sourceVersion();
  const xml::ApplySourceEditResult result = app.document().applySourceEdit(svg::source::SourceEdit{
      .start = edit.offset,
      .end = edit.offset + edit.removedLength,
      .replacement = std::string(edit.replacement),
      .deferDraftRetry = whileTyping,
  });
  // INVARIANT: Look at the version too. An edit that stays a draft can let the document accept
  // another draft, which can replace the selected elements.
  if (result.applied || app.document().sourceVersion() != versionBefore) {
    RemapSelectionAfterStructuredSourceEdit(app, selectionTargets);
  }
  if (result.applied) {
    return PaneEditOutcome::Taken;
  }
  if (result.limitExceeded) {
    return PaneEditOutcome::RefusedAtLimit;
  }
  return app.document().lastSourceEditKeptAsDraft() ? PaneEditOutcome::Taken
                                                    : PaneEditOutcome::Locked;
}

/// Change the pane text of the document to \p newSource with one edit. Without a document, open
/// the text.
PaneEditOutcome ApplyPaneText(EditorApp& app, std::string_view newSource, bool whileTyping) {
  if (!app.hasDocument() || !app.document().hasSourceView()) {
    app.applyMutation(EditorCommand::ReplaceDocumentCommand(std::string(newSource)));
    return PaneEditOutcome::Taken;
  }
  if (app.document().sourceView().hasLimitError()) {
    app.document().discardRefusedEditDiagnostic();
  }
  const std::string pane = app.document().paneText();
  const std::optional<SourceTextEdit> edit = BuildSingleSourceTextEdit(pane, newSource);
  return edit.has_value() ? ApplyPaneEdit(app, *edit, whileTyping) : PaneEditOutcome::Taken;
}

}  // namespace

void ApplySourceWriteback(EditorApp& app, std::string_view newSource,
                          std::string* previousSourceText,
                          std::optional<std::string>* lastWritebackSourceText) {
  *previousSourceText = std::string(newSource);
  *lastWritebackSourceText = *previousSourceText;
  (void)ApplyPaneText(app, newSource, /*whileTyping=*/false);
}

bool RetryDeferredDrafts(EditorApp& app) {
  if (!app.hasDocument() || !app.document().hasSourceView() ||
      !app.document().sourceView().hasDeferredDraftRetry()) {
    return false;
  }
  const std::vector<SelectionRemapTarget> selectionTargets = CaptureSelectionRemapTargets(app);
  if (app.document().retryDrafts()) {
    RemapSelectionAfterStructuredSourceEdit(app, selectionTargets);
  }
  return true;
}

DispatchSourceTextChangeResult DispatchSourceTextChange(
    EditorApp& app, std::string_view newSource, std::string* previousSourceText,
    std::optional<std::string>* lastWritebackSourceText, bool whileTyping) {
  if (lastWritebackSourceText->has_value() && newSource == **lastWritebackSourceText) {
    *previousSourceText = std::string(newSource);
    lastWritebackSourceText->reset();
    return DispatchSourceTextChangeResult{
        .dispatchedMutation = false,
        .skippedSelfWriteback = true,
    };
  }

  if (newSource == *previousSourceText) {
    return {};
  }

  lastWritebackSourceText->reset();
  const PaneEditOutcome outcome = ApplyPaneText(app, newSource, whileTyping);
  if (outcome != PaneEditOutcome::Taken) {
    // INVARIANT: Keep the old baseline. The next change then differs from it and brings this text
    // too.
    return DispatchSourceTextChangeResult{.refusedAtLimit =
                                              outcome == PaneEditOutcome::RefusedAtLimit};
  }

  *previousSourceText = std::string(newSource);
  return DispatchSourceTextChangeResult{
      .dispatchedMutation = true,
      .skippedSelfWriteback = false,
  };
}

namespace {

/// Apply the edit intents to the document one by one, and then what is left of the change to
/// \p newSource as one edit.
///
/// @param app Active editor document owner.
/// @param intents Edits of the pane text, each of the text after the ones before.
/// @param newSource Pane text after the batch.
/// @param whileTyping Whether other drafts and a read of the whole text wait for a pause.
/// @param workingSource Pane text of the document. Gets the edits that it took.
PaneEditOutcome ApplySourceIntentBatch(EditorApp& app, std::span<const SourceEditIntent> intents,
                                       std::string_view newSource, bool whileTyping,
                                       std::string* workingSource) {
  if (!app.document().hasSourceView() || app.document().paneText() != *workingSource) {
    return ApplyPaneText(app, newSource, whileTyping);
  }
  // INVARIANT: The edits of a batch reach the document together. Only the text after the last one
  // counts, so nothing reads the whole text for one in between.
  const bool isBatch = intents.size() > 1;
  for (const SourceEditIntent& intent : intents) {
    if (intent.offset > workingSource->size() ||
        intent.removedLength > workingSource->size() - intent.offset) {
      break;
    }
    const SourceTextEdit edit{
        .offset = intent.offset,
        .removedLength = intent.removedLength,
        .replacement = intent.replacement,
    };
    const PaneEditOutcome outcome = ApplyPaneEdit(app, edit, whileTyping || isBatch);
    if (outcome == PaneEditOutcome::RefusedAtLimit && isBatch) {
      break;
    }
    if (outcome != PaneEditOutcome::Taken) {
      return outcome;
    }
    workingSource->replace(intent.offset, intent.removedLength, intent.replacement);
  }
  const PaneEditOutcome outcome = ApplyPaneText(app, newSource, whileTyping);
  if (!whileTyping) {
    (void)RetryDeferredDrafts(app);
  }
  return outcome;
}

}  // namespace

DispatchSourceTextChangeResult DispatchSourceEditIntents(
    EditorApp& app, const std::vector<SourceEditIntent>& intents, std::string_view newSource,
    std::string* previousSourceText, std::optional<std::string>* lastWritebackSourceText,
    bool whileTyping) {
  if (lastWritebackSourceText->has_value() && newSource == **lastWritebackSourceText) {
    *previousSourceText = std::string(newSource);
    lastWritebackSourceText->reset();
    return DispatchSourceTextChangeResult{
        .dispatchedMutation = false,
        .skippedSelfWriteback = true,
    };
  }

  if (newSource == *previousSourceText) {
    return {};
  }

  if (intents.empty()) {
    return DispatchSourceTextChange(app, newSource, previousSourceText, lastWritebackSourceText,
                                    whileTyping);
  }

  std::string workingSource = *previousSourceText;
  lastWritebackSourceText->reset();
  const PaneEditOutcome outcome =
      ApplySourceIntentBatch(app, intents, newSource, whileTyping, &workingSource);
  if (outcome != PaneEditOutcome::Taken) {
    const bool appliedEarlierIntents = workingSource != *previousSourceText;
    *previousSourceText = std::move(workingSource);
    return DispatchSourceTextChangeResult{
        .dispatchedMutation = appliedEarlierIntents,
        .refusedAtLimit = outcome == PaneEditOutcome::RefusedAtLimit,
    };
  }

  *previousSourceText = std::string(newSource);
  return DispatchSourceTextChangeResult{
      .dispatchedMutation = true,
      .skippedSelfWriteback = false,
  };
}

namespace {

/// Whether the document can take \p edit, whose range is in the pane's text.
bool CanCommitDocumentSourceEdit(EditorApp& app, const SourceEditIntent& edit) {
  if (!app.structuredEditingEnabled() || !app.hasDocument() || !app.document().hasSourceView() ||
      app.document().hasPendingMutations()) {
    return false;
  }
  const svg::source::SourceView& view = app.document().sourceView();
  const std::size_t size = view.paneSize();
  if (edit.offset > size || edit.removedLength > size - edit.offset || view.hasLimitError()) {
    return false;
  }
  // INVARIANT: Refuse an edit of text that is not accepted. The document would keep the edit as
  // unaccepted text too, instead of applying it.
  const std::size_t start = view.paneToDocumentOffset(edit.offset);
  const std::size_t end = view.paneToDocumentOffset(edit.offset + edit.removedLength);
  return view.documentToPaneOffset(start) == edit.offset && end - start == edit.removedLength &&
         !view.drafts().overlaps(start, end);
}

bool ProjectCommittedSource(EditorApp& app, const xml::ApplySourceEditResult& result,
                            const std::vector<SelectionRemapTarget>& beforeSelection) {
  if (result.diagnostic) {
    return false;
  }
  RemapSelectionAfterStructuredSourceEdit(app, beforeSelection);
  return true;
}

bool ValidateStructuredSourceEdits(EditorApp& app, std::span<const SourceEditIntent> edits) {
  if (edits.empty()) {
    return false;
  }
  for (std::size_t i = 0; i < edits.size(); ++i) {
    if (!CanCommitDocumentSourceEdit(app, edits[i])) {
      return false;
    }
    if (i > 0 && edits[i].offset < edits[i - 1].offset + edits[i - 1].removedLength) {
      return false;
    }
  }
  return true;
}

struct CommittedSourceStepResult {
  bool ok = false;
  /// Whether the pane text has the edit, also if the document did not accept it.
  bool changedText = false;
  svg::source::SourceByteDelta delta;
};

std::size_t ShiftedOffset(const SourceEditIntent& edit, std::ptrdiff_t offsetShift) {
  return static_cast<std::size_t>(static_cast<std::ptrdiff_t>(edit.offset) + offsetShift);
}

CommittedSourceStepResult ApplyCommittedSourceEditStep(
    EditorApp& app, const SourceEditIntent& edit, std::ptrdiff_t offsetShift,
    std::uint64_t expectedVersion, const std::vector<SelectionRemapTarget>& selection) {
  const std::size_t shiftedOffset = ShiftedOffset(edit, offsetShift);
  const std::string before = app.document().paneText();
  auto result = app.document().applySourceEdit(svg::source::SourceEdit{
      .start = shiftedOffset,
      .end = shiftedOffset + edit.removedLength,
      .replacement = std::string(edit.replacement),
      .expectedVersion = expectedVersion,
  });
  if (!result.applied || result.sourceDeltas.size() != 1) {
    return CommittedSourceStepResult{
        .ok = false,
        .changedText = result.applied || app.document().lastSourceEditKeptAsDraft(),
    };
  }
  if (!ProjectCommittedSource(app, result, selection)) {
    return CommittedSourceStepResult{.ok = false, .changedText = true};
  }
  const xml::XMLSourceDelta& delta = result.sourceDeltas.front();
  return CommittedSourceStepResult{
      .ok = true,
      .changedText = true,
      .delta =
          {
              .start = app.document().sourceView().paneToDocumentOffset(delta.offset),
              .paneStart = delta.offset,
              .oldLength = delta.removedLength,
              .newText = app.document().paneText().substr(delta.offset, delta.insertedLength),
              .oldText = before.substr(delta.offset, delta.removedLength),
          },
  };
}

}  // namespace

std::optional<std::vector<svg::source::SourceByteDelta>> CommitStructuredSourceEdits(
    EditorApp& app, std::span<const SourceEditIntent> edits, std::uint64_t sourceVersion) {
  if (!ValidateStructuredSourceEdits(app, edits)) {
    return std::nullopt;
  }

  const std::string before = app.document().paneText();
  const auto selection = CaptureSelectionRemapTargets(app);
  std::vector<svg::source::SourceByteDelta> deltas;
  deltas.reserve(edits.size());

  // INVARIANT: Each edit is taken back alone. One edit over all of them would contain the broken
  // text between them, and then the document could not accept it.
  std::vector<svg::source::SourceEdit> reverts;
  reverts.reserve(edits.size());

  std::ptrdiff_t offsetShift = 0;
  std::uint64_t expectedVersion = sourceVersion;
  for (const SourceEditIntent& edit : edits) {
    const CommittedSourceStepResult step =
        ApplyCommittedSourceEditStep(app, edit, offsetShift, expectedVersion, selection);
    if (step.changedText) {
      const std::size_t start = ShiftedOffset(edit, offsetShift);
      reverts.push_back({.start = start,
                         .end = start + edit.replacement.size(),
                         .replacement = before.substr(edit.offset, edit.removedLength)});
    }
    if (!step.ok) {
      for (const svg::source::SourceEdit& revert : reverts | std::views::reverse) {
        (void)app.document().applySourceEdit(revert);
      }
      if (!reverts.empty()) {
        app.document().discardRefusedEditDiagnostic();
        // INVARIANT: Look for the selected elements again. Taking an edit back can let the document
        // accept other drafts, which can replace them.
        RemapSelectionAfterStructuredSourceEdit(app, selection);
      }
      return std::nullopt;
    }
    offsetShift += static_cast<std::ptrdiff_t>(step.delta.newText.size()) -
                   static_cast<std::ptrdiff_t>(step.delta.oldLength);
    expectedVersion = app.document().sourceView().sourceVersion();
    deltas.push_back(step.delta);
  }
  return deltas;
}

std::optional<svg::source::SourceByteDelta> CommitStructuredSourceEdit(
    EditorApp& app, const SourceEditIntent& edit, std::uint64_t sourceVersion) {
  const SourceEditIntent single[1] = {edit};
  std::optional<std::vector<svg::source::SourceByteDelta>> deltas =
      CommitStructuredSourceEdits(app, single, sourceVersion);
  if (!deltas.has_value() || deltas->size() != 1) {
    return std::nullopt;
  }
  return std::move(deltas->front());
}

}  // namespace donner::editor
