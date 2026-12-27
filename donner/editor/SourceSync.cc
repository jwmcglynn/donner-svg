#include "donner/editor/SourceSync.h"

#include <algorithm>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "donner/base/FileOffset.h"
#include "donner/base/ParseResult.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/base/xml/XMLTokenizer.h"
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

struct StructuredApplyResult {
  bool applied = false;
  bool keptAsDraft = false;
  bool refusedAtLimit = false;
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

std::optional<std::string> ApplySourceTextEdit(std::string_view source,
                                               const SourceEditIntent& intent) {
  if (intent.offset > source.size() || intent.removedLength > source.size() - intent.offset) {
    return std::nullopt;
  }

  std::string result(source);
  result.replace(intent.offset, intent.removedLength, intent.replacement);
  return result;
}

bool QueueEditorSourceRecovery(EditorApp& app, std::string_view source, bool preserveUndo = true) {
  app.applyMutation(EditorCommand::ReplaceDocumentCommand(std::string(source), preserveUndo));
  return true;
}

bool ContainsCompleteDoctype(std::string_view text) {
  bool found = false;
  xml::detail::XMLTokenizerImpl tokenizer(text);
  tokenizer.run([&](const xml::XMLToken& token) {
    if (!found && token.type == xml::XMLTokenType::Doctype) {
      const std::string_view tok = token.text(text);
      if (tok.size() >= 2 && tok.back() == '>' && tok[tok.size() - 2] == ']') {
        found = true;
      }
    }
  });
  return found;
}

bool PaneMatchesPreviousSource(const svg::source::SourceView& sourceView,
                               std::string_view previousSource) {
  auto matches = [previousSource](std::string_view pane) {
    if (pane == previousSource) {
      return true;
    }
    // Allow trailing-newline omission by the editor text buffer.
    return pane.size() == previousSource.size() + 1 && pane.back() == '\n' &&
           pane.substr(0, previousSource.size()) == previousSource;
  };
  if (!sourceView.hasDrafts()) {
    return matches(sourceView.sourceText());
  }
  return matches(sourceView.paneText());
}

bool TouchesSpecialDoctypeOrEntityBytes(std::string_view text) {
  if (text.find('&') != std::string_view::npos || text.find('%') != std::string_view::npos) {
    return true;
  }
  bool sawDeclaration = false;
  xml::Tokenize(text, [&](const xml::XMLToken& token) {
    if (token.type == xml::XMLTokenType::Doctype || token.type == xml::XMLTokenType::Comment ||
        token.type == xml::XMLTokenType::CData ||
        token.type == xml::XMLTokenType::ProcessingInstruction) {
      sawDeclaration = true;
    }
  });
  return sawDeclaration;
}

bool DoctypeInternalSubsetRequiresFullReparse(const svg::source::SourceView& view,
                                              std::size_t offset, std::size_t removedLength,
                                              std::string_view replacement) {
  if (!view.document().xmlDocument().declaresDoctypeInternalSubset()) {
    return false;
  }
  if (offset < view.prologBytes() || TouchesSpecialDoctypeOrEntityBytes(replacement)) {
    return true;
  }
  const std::string_view src = view.sourceText();
  const std::size_t docStart = view.paneToDocumentOffset(offset);
  const std::size_t docEnd =
      std::min(src.size(), view.paneToDocumentOffset(offset + removedLength));
  return docStart < docEnd && docStart < src.size() &&
         TouchesSpecialDoctypeOrEntityBytes(src.substr(docStart, docEnd - docStart));
}

bool CanRunStructuredSourceEdit(const EditorApp& app, std::string_view previousSource,
                                const SourceTextEdit& edit) {
  if (!app.structuredEditingEnabled() || !app.hasDocument() || !app.document().hasSourceView()) {
    return false;
  }
  const svg::source::SourceView& sourceView = app.document().sourceView();
  if (DoctypeInternalSubsetRequiresFullReparse(sourceView, edit.offset, edit.removedLength,
                                               edit.replacement) ||
      ContainsCompleteDoctype(edit.replacement)) {
    return false;
  }
  return PaneMatchesPreviousSource(sourceView, previousSource);
}

StructuredApplyResult TryApplyStructuredSourceEdit(EditorApp& app, std::string_view previousSource,
                                                   const SourceTextEdit& edit) {
  if (!CanRunStructuredSourceEdit(app, previousSource, edit)) {
    return {};
  }
  const svg::source::SourceView& sourceView = app.document().sourceView();
  const std::vector<SelectionRemapTarget> selectionTargets = CaptureSelectionRemapTargets(app);

  const xml::ApplySourceEditResult result = app.document().applySourceEdit(svg::source::SourceEdit{
      .start = edit.offset,
      .end = edit.offset + edit.removedLength,
      .replacement = std::string(edit.replacement),
      .expectedVersion = sourceView.sourceVersion(),
      .allowFullDocumentReparse = false,
  });

  if (result.limitExceeded) {
    return StructuredApplyResult{.keptAsDraft = true, .refusedAtLimit = true};
  }
  if (!result.applied && app.document().lastSourceEditFailureReason() ==
                             svg::source::SourceEditFailureReason::RequiresFullDocumentReparse) {
    return {};
  }
  if (result.applied && !result.diagnostic.has_value()) {
    RemapSelectionAfterStructuredSourceEdit(app, selectionTargets);
  }
  return StructuredApplyResult{
      .applied = result.applied,
      .keptAsDraft = !result.applied && app.document().lastSourceEditKeptAsDraft()};
}

/// Apply a whole-text change as one edit through `SourceView`.
StructuredApplyResult TryApplyStructuredSourceChange(EditorApp& app,
                                                     std::string_view previousSource,
                                                     std::string_view newSource) {
  if (app.hasDocument() && app.document().hasSourceView() &&
      app.document().sourceView().hasLimitError()) {
    app.document().discardRefusedEditDiagnostic();
  }
  std::string paneBaseline;
  std::string_view baseline = previousSource;
  if (app.hasDocument() && app.document().hasSourceView() &&
      app.document().sourceView().hasDrafts()) {
    paneBaseline = app.document().sourceView().paneText();
    baseline = paneBaseline;
  }
  std::optional<SourceTextEdit> edit = BuildSingleSourceTextEdit(baseline, newSource);
  if (!edit.has_value()) {
    return {};
  }
  return TryApplyStructuredSourceEdit(app, baseline, *edit);
}

}  // namespace

void QueueSourceWritebackReparse(EditorApp& app, std::string_view newSource,
                                 std::string* previousSourceText,
                                 std::optional<std::string>* lastWritebackSourceText) {
  *previousSourceText = std::string(newSource);
  *lastWritebackSourceText = *previousSourceText;

  app.applyMutation(
      EditorCommand::ReplaceDocumentCommand(*previousSourceText, /*preserveUndoOnReparse=*/true));
}

DispatchSourceTextChangeResult DispatchSourceTextChange(
    EditorApp& app, std::string_view newSource, std::string* previousSourceText,
    std::optional<std::string>* lastWritebackSourceText) {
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
  const StructuredApplyResult result =
      TryApplyStructuredSourceChange(app, *previousSourceText, newSource);
  if (result.refusedAtLimit) {
    return DispatchSourceTextChangeResult{.refusedAtLimit = true};
  }

  if (!result.applied && !result.keptAsDraft) {
    (void)QueueEditorSourceRecovery(app, newSource);
  }

  *previousSourceText = std::string(newSource);
  return DispatchSourceTextChangeResult{
      .dispatchedMutation = true,
      .skippedSelfWriteback = false,
  };
}

/// Apply all of a batch as one edit after a limit refused one of its edits. The result of the batch
/// can fit although a step of it does not.
///
/// @param app Active editor document owner.
/// @param newSource Source text after the batch.
/// @param workingSource Source of the document. Set to \p newSource unless the edit is refused.
/// @return False if a limit refuses this edit too.
bool ApplyRefusedBatchAsOneEdit(EditorApp& app, std::string_view newSource,
                                std::string* workingSource) {
  app.document().discardRefusedEditDiagnostic();
  const std::optional<SourceTextEdit> edit = BuildSingleSourceTextEdit(*workingSource, newSource);
  if (!edit.has_value()) {
    return true;
  }
  const StructuredApplyResult result = TryApplyStructuredSourceEdit(app, *workingSource, *edit);
  if (result.refusedAtLimit) {
    return false;
  }
  if (!result.applied && !result.keptAsDraft) {
    (void)QueueEditorSourceRecovery(app, newSource);
  }
  *workingSource = std::string(newSource);
  return true;
}

bool IntentBatchRequiresFullReparse(const EditorApp& app,
                                    const std::vector<SourceEditIntent>& intents,
                                    std::string_view newSource) {
  if (!app.hasDocument() || !app.document().hasSourceView()) {
    return false;
  }
  if (ContainsCompleteDoctype(newSource)) {
    return true;
  }
  const svg::source::SourceView& view = app.document().sourceView();
  if (!view.document().xmlDocument().declaresDoctypeInternalSubset()) {
    return false;
  }
  return std::ranges::any_of(intents, [&view](const SourceEditIntent& intent) {
    return DoctypeInternalSubsetRequiresFullReparse(view, intent.offset, intent.removedLength,
                                                    intent.replacement);
  });
}

/// Apply each edit intent through `SourceView`.
bool ApplySourceIntentBatch(EditorApp& app, const std::vector<SourceEditIntent>& intents,
                            std::string_view newSource, std::string* workingSource) {
  if (IntentBatchRequiresFullReparse(app, intents, newSource)) {
    (void)QueueEditorSourceRecovery(app, newSource);
    *workingSource = std::string(newSource);
    return true;
  }
  for (const SourceEditIntent& intent : intents) {
    std::optional<std::string> nextSource = ApplySourceTextEdit(*workingSource, intent);
    if (!nextSource.has_value()) {
      (void)QueueEditorSourceRecovery(app, newSource);
      *workingSource = std::string(newSource);
      return true;
    }

    const SourceTextEdit edit{
        .offset = intent.offset,
        .removedLength = intent.removedLength,
        .replacement = intent.replacement,
    };
    const StructuredApplyResult result = TryApplyStructuredSourceEdit(app, *workingSource, edit);
    if (result.refusedAtLimit) {
      return intents.size() > 1 && ApplyRefusedBatchAsOneEdit(app, newSource, workingSource);
    }
    if (!result.applied && !result.keptAsDraft) {
      (void)QueueEditorSourceRecovery(app, newSource);
      *workingSource = std::string(newSource);
      return true;
    }
    *workingSource = std::move(*nextSource);
  }
  return true;
}

DispatchSourceTextChangeResult DispatchSourceEditIntents(
    EditorApp& app, const std::vector<SourceEditIntent>& intents, std::string_view newSource,
    std::string* previousSourceText, std::optional<std::string>* lastWritebackSourceText) {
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
    return DispatchSourceTextChange(app, newSource, previousSourceText, lastWritebackSourceText);
  }

  std::string workingSource = *previousSourceText;
  lastWritebackSourceText->reset();
  if (!ApplySourceIntentBatch(app, intents, newSource, &workingSource)) {
    const bool appliedEarlierIntents = workingSource != *previousSourceText;
    *previousSourceText = std::move(workingSource);
    return DispatchSourceTextChangeResult{
        .dispatchedMutation = appliedEarlierIntents,
        .refusedAtLimit = true,
    };
  }

  if (workingSource != newSource) {
    (void)QueueEditorSourceRecovery(app, newSource);
  }

  *previousSourceText = std::string(newSource);
  return DispatchSourceTextChangeResult{
      .dispatchedMutation = true,
      .skippedSelfWriteback = false,
  };
}

namespace {

bool CanCommitDocumentSourceEdit(EditorApp& app, const SourceEditIntent& edit) {
  if (!app.structuredEditingEnabled() || !app.hasDocument() || !app.document().hasSourceView() ||
      app.document().hasPendingMutations() || app.document().hasDrafts()) {
    return false;
  }
  const std::size_t size = app.document().sourceText().size();
  return edit.offset <= size && edit.removedLength <= size - edit.offset;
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

void RollbackCommittedSource(EditorApp& app, std::string_view before) {
  if (QueueEditorSourceRecovery(app, before)) {
    std::ignore = app.flushFrame();
  }
}

struct CommittedSourceStepResult {
  bool ok = false;
  bool needsRollback = false;
  xml::XMLSourceDelta delta;
};

CommittedSourceStepResult ApplyCommittedSourceEditStep(
    EditorApp& app, const SourceEditIntent& edit, std::ptrdiff_t offsetShift,
    std::uint64_t expectedVersion, bool hasAppliedDeltas,
    const std::vector<SelectionRemapTarget>& selection) {
  const std::size_t shiftedOffset =
      static_cast<std::size_t>(static_cast<std::ptrdiff_t>(edit.offset) + offsetShift);
  auto result = app.document().applySourceEdit(svg::source::SourceEdit{
      .start = shiftedOffset,
      .end = shiftedOffset + edit.removedLength,
      .replacement = std::string(edit.replacement),
      .expectedVersion = expectedVersion,
  });
  if (!result.applied || result.sourceDeltas.size() != 1) {
    return CommittedSourceStepResult{
        .ok = false,
        .needsRollback = hasAppliedDeltas || result.applied,
    };
  }
  if (!ProjectCommittedSource(app, result, selection)) {
    return CommittedSourceStepResult{.ok = false, .needsRollback = true};
  }
  return CommittedSourceStepResult{
      .ok = true,
      .needsRollback = false,
      .delta = result.sourceDeltas.front(),
  };
}

}  // namespace

std::optional<std::vector<xml::XMLSourceDelta>> CommitStructuredSourceEdits(
    EditorApp& app, std::span<const SourceEditIntent> edits, std::uint64_t sourceVersion) {
  if (!ValidateStructuredSourceEdits(app, edits)) {
    return std::nullopt;
  }

  const std::string before(app.document().sourceText());
  const auto selection = CaptureSelectionRemapTargets(app);
  std::vector<xml::XMLSourceDelta> deltas;
  deltas.reserve(edits.size());

  std::ptrdiff_t offsetShift = 0;
  std::uint64_t expectedVersion = sourceVersion;
  for (const SourceEditIntent& edit : edits) {
    const CommittedSourceStepResult step = ApplyCommittedSourceEditStep(
        app, edit, offsetShift, expectedVersion, !deltas.empty(), selection);
    if (!step.ok) {
      if (step.needsRollback) {
        RollbackCommittedSource(app, before);
      }
      return std::nullopt;
    }
    offsetShift += static_cast<std::ptrdiff_t>(step.delta.insertedLength) -
                   static_cast<std::ptrdiff_t>(step.delta.removedLength);
    expectedVersion = app.document().sourceView().sourceVersion();
    deltas.push_back(step.delta);
  }
  return deltas;
}

std::optional<xml::XMLSourceDelta> CommitStructuredSourceEdit(EditorApp& app,
                                                              const SourceEditIntent& edit,
                                                              std::uint64_t sourceVersion) {
  const SourceEditIntent single[1] = {edit};
  std::optional<std::vector<xml::XMLSourceDelta>> deltas =
      CommitStructuredSourceEdits(app, single, sourceVersion);
  if (!deltas.has_value() || deltas->size() != 1) {
    return std::nullopt;
  }
  return std::move(deltas->front());
}

}  // namespace donner::editor
