#include "donner/editor/UndoStepRecorder.h"

#include <algorithm>
#include <limits>
#include <utility>

#include "donner/base/FileOffset.h"
#include "donner/svg/source/SourceView.h"

namespace donner::editor {

namespace {

/// Label of the first part of an edit that another edit divided.
constexpr std::string_view kPartLabel = "Edit canvas";

/// Places in the pane of the opening tags of \p selection.
std::vector<std::size_t> CaptureSelectionOffsets(const AsyncSVGDocument& document,
                                                 std::span<const svg::SVGElement> selection) {
  std::vector<std::size_t> offsets;
  if (!document.hasSourceView()) {
    return offsets;
  }
  const svg::source::SourceView& view = document.sourceView();
  offsets.reserve(selection.size());
  for (const svg::SVGElement& element : selection) {
    if (const std::optional<SourceRange> open = view.openingTagRange(element);
        open.has_value() && open->start.offset.has_value()) {
      offsets.push_back(view.documentToPaneOffset(*open->start.offset));
    }
  }
  return offsets;
}

/// Add \p change to \p changes, or merge it into the last one if that is at \p firstMergeable or
/// behind it and has the bytes that \p change replaces.
void AppendOrMerge(std::vector<UndoTextChange>& changes, std::size_t firstMergeable,
                   const UndoTextChange& change) {
  if (changes.size() <= firstMergeable || changes.back().offset != change.offset ||
      changes.back().newBytes != change.oldBytes) {
    changes.push_back(change);
    return;
  }
  changes.back().newBytes = change.newBytes;
  if (changes.back().oldBytes == changes.back().newBytes) {
    changes.pop_back();
  }
}

/// Take \p changes back in \p pane.
///
/// @return False if the text does not have them. \p pane has no useful value then.
bool RevertChanges(std::span<const UndoTextChange> changes, std::string* pane) {
  for (auto it = changes.rbegin(); it != changes.rend(); ++it) {
    if (it->offset > pane->size() ||
        pane->compare(it->offset, it->newBytes.size(), it->newBytes) != 0) {
      return false;
    }
    pane->replace(it->offset, it->newBytes.size(), it->oldBytes);
  }
  return true;
}

/// The last changes of \p changes that lead from \p beforeSource to the accepted text of
/// \p document. Each one is at its own place in the pane, so broken text between them is in none.
///
/// @return The changes, or `std::nullopt` if the document changed in another way.
std::optional<std::vector<UndoTextChange>> FindChangesSince(
    const AsyncSVGDocument& document, const std::vector<UndoTextChange>& changes,
    std::string_view beforeSource) {
  std::string source(document.sourceText());
  svg::source::SourceDraftList drafts = document.sourceView().drafts();
  for (std::size_t i = changes.size(); i > 0; --i) {
    const UndoTextChange& change = changes[i - 1];
    const std::size_t offset = drafts.paneToDocumentOffset(change.offset);
    if (offset > source.size() || source.compare(offset, change.newBytes.size(), change.newBytes)) {
      return std::nullopt;
    }
    source.replace(offset, change.newBytes.size(), change.oldBytes);
    drafts.shiftAfterDocumentEdit(offset, change.newBytes.size(), change.oldBytes.size());
    if (source == beforeSource) {
      return std::vector<UndoTextChange>(changes.begin() + static_cast<std::ptrdiff_t>(i - 1),
                                         changes.end());
    }
  }
  return std::nullopt;
}

/// The changes of the pane text since the accepted text was \p beforeSource.
///
/// @param recorded Changes that commands made, with older ones in front.
std::vector<UndoTextChange> BuildPaneUndoChanges(const AsyncSVGDocument& document,
                                                 const std::vector<UndoTextChange>& recorded,
                                                 std::string_view beforeSource) {
  std::optional<UndoTextChange> change =
      computeMinimalUndoTextChange(beforeSource, document.sourceText());
  if (!change.has_value()) {
    return {};
  }
  const svg::source::SourceView& view = document.sourceView();
  if (view.drafts().overlaps(change->offset, change->offset + change->newBytes.size())) {
    if (std::optional<std::vector<UndoTextChange>> changes =
            FindChangesSince(document, recorded, beforeSource)) {
      return *std::move(changes);
    }
  }
  change->offset = view.documentToPaneOffset(change->offset);
  return {*std::move(change)};
}

}  // namespace

UndoStart UndoStepRecorder::start() {
  if (gesture_.has_value() || !document_.hasSourceView()) {
    return UndoStart();
  }
  return UndoStart(newStart());
}

void UndoStepRecorder::record(std::string label, const UndoStart& start,
                              std::optional<std::vector<svg::SVGElement>> selectionBefore) {
  if (gesture_.has_value() || start.state_ == nullptr || !document_.hasSourceView()) {
    return;
  }
  forgetOpenStart(start.state_);
  const bool restoreSelection = selectionBefore.has_value();
  addWaitingStep(Step{
      .label = std::move(label),
      .start = start.state_,
      .selected = std::move(selectionBefore).value_or(std::vector<svg::SVGElement>{}),
      .restoreSelection = restoreSelection,
  });
}

void UndoStepRecorder::beginGesture(std::string label) {
  if (gesture_.has_value() || !document_.hasSourceView()) {
    return;
  }
  gesture_ = Step{
      .label = std::move(label),
      .start = newStart(),
      .selected = selection_,
      .restoreSelection = true,
  };
  captureSelections();
}

void UndoStepRecorder::endGesture() {
  if (!gesture_.has_value()) {
    return;
  }
  Step step = std::move(*gesture_);
  gesture_.reset();
  forgetOpenStart(step.start);
  addWaitingStep(std::move(step));
  recordWaitingSteps();
}

std::optional<UndoStepRecorder::CancelledGesture> UndoStepRecorder::cancelGesture() {
  if (!gesture_.has_value()) {
    return std::nullopt;
  }
  Step step = std::move(*gesture_);
  gesture_.reset();
  forgetOpenStart(step.start);
  document_.queue().dropFrom(step.start->commandPosition);

  CancelledGesture result{.selected = std::move(step.selected)};
  if (step.start->reached) {
    const std::string pane = document_.paneText();
    result.changes = changesBetween(*step.start, End{.pane = pane, .changeIndex = changes_.size()});
    result.selectionBefore = std::move(step.selectionBefore);
    if (step.start->changeIndex < changes_.size()) {
      changes_.erase(changes_.begin() + static_cast<std::ptrdiff_t>(step.start->changeIndex),
                     changes_.end());
    }
  }
  return result;
}

void UndoStepRecorder::relabelGesture(std::string label) {
  if (gesture_.has_value()) {
    gesture_->label = std::move(label);
  }
}

bool UndoStepRecorder::flushDocument() {
  absorbedChanges_ = 0;
  absorbedUndoStep_ = false;
  const bool applied =
      document_.flushFrame([this](std::uint64_t commandPosition) { reachStarts(commandPosition); });
  reachStarts(std::numeric_limits<std::uint64_t>::max());
  return applied;
}

void UndoStepRecorder::recordWaitingSteps() {
  if (!document_.hasSourceView()) {
    waiting_.clear();
    return;
  }
  if (document_.hasPendingMutations()) {
    return;
  }
  reachStarts(std::numeric_limits<std::uint64_t>::max());
  if (waiting_.empty()) {
    if (earliestOpenStart() == nullptr) {
      changes_.clear();
    }
    return;
  }
  const std::string pane = document_.paneText();
  recordWaitingStepsUntil(End{.pane = pane, .changeIndex = changes_.size(), .isCurrent = true});
}

void UndoStepRecorder::recordWaitingStepsUntil(const End& lastEnd) {
  const std::shared_ptr<UndoStartState> open = earliestOpenStart();
  const std::vector<Step> steps = std::exchange(waiting_, {});
  const UndoStartState& first = *steps.front().start;
  if (open != nullptr && open->changeIndex < first.changeIndex) {
    recordPart(open, End{.pane = first.pane, .changeIndex = first.changeIndex});
  }
  const auto endAt = [](const UndoStartState& start) {
    return End{.pane = start.pane, .changeIndex = start.changeIndex};
  };
  for (std::size_t i = 0; i + 1 < steps.size(); ++i) {
    recordStep(steps[i], endAt(*steps[i + 1].start));
  }

  if (gesture_.has_value()) {
    const UndoStartState start = *gesture_->start;
    recordStep(steps.back(), endAt(start));
    startAgainFrom(start.changeIndex, start.source, start.pane);
  } else {
    recordStep(steps.back(), lastEnd);
    startAgainFrom(changes_.size(), document_.sourceText(), lastEnd.pane);
  }
}

void UndoStepRecorder::divideAtOtherEdit(std::span<const UndoTextChange> edit) {
  if (!document_.hasSourceView()) {
    changes_.clear();
    return;
  }
  const std::string pane = document_.paneText();
  if (std::string paneBefore = pane; RevertChanges(edit, &paneBefore)) {
    const End end{.pane = paneBefore, .changeIndex = changes_.size()};
    if (!waiting_.empty() && !document_.hasPendingMutations()) {
      recordWaitingStepsUntil(end);
    }
    if (const std::shared_ptr<UndoStartState> open = earliestOpenStart();
        open != nullptr && !changes_.empty()) {
      recordPart(open, end);
    }
  }
  startAgainFrom(changes_.size(), document_.sourceText(), pane);
}

void UndoStepRecorder::recordOpenEdits() {
  if (!document_.hasSourceView() || document_.hasPendingMutations() || changes_.empty()) {
    return;
  }
  const std::shared_ptr<UndoStartState> open = earliestOpenStart();
  if (open == nullptr) {
    return;
  }
  const std::string pane = document_.paneText();
  recordPart(open, End{.pane = pane, .changeIndex = changes_.size(), .isCurrent = true});
  startAgainFrom(changes_.size(), document_.sourceText(), pane);
}

void UndoStepRecorder::documentReplaced() {
  startAgainFrom(changes_.size(), document_.sourceText(), document_.paneText());
}

void UndoStepRecorder::reset() {
  waiting_.clear();
  gesture_.reset();
  reachStarts(std::numeric_limits<std::uint64_t>::max());
  documentReplaced();
}

std::shared_ptr<UndoStartState> UndoStepRecorder::newStart() {
  auto start = std::make_shared<UndoStartState>();
  if (document_.hasPendingMutations()) {
    // INVARIANT: Note the selection here. The flush applies the commands of both edits before it
    // updates the selection.
    if (!waiting_.empty() && !waiting_.back().selectedAfter.has_value()) {
      waiting_.back().selectedAfter = queuedSelection_.value_or(selection_);
    }
    start->commandPosition = document_.queue().split();
  } else {
    recordWaitingSteps();
    (void)document_.sourceView().takePendingByteDeltas();
    start->commandPosition = document_.queue().endPosition();
    reach(*start);
  }
  openStarts_.push_back(start);
  return start;
}

void UndoStepRecorder::reach(UndoStartState& start) {
  start.reached = true;
  start.source = std::string(document_.sourceText());
  start.pane = document_.paneText();
  start.changeIndex = changes_.size();
}

void UndoStepRecorder::reachStarts(std::uint64_t commandPosition) {
  absorbFlushedChanges();
  const auto reachIfWaiting = [this, commandPosition](UndoStartState& start) {
    if (!start.reached && start.commandPosition <= commandPosition) {
      reach(start);
    }
  };
  for (const std::weak_ptr<UndoStartState>& open : openStarts_) {
    if (const std::shared_ptr<UndoStartState> start = open.lock()) {
      reachIfWaiting(*start);
    }
  }
  for (const Step& step : waiting_) {
    reachIfWaiting(*step.start);
  }
  captureSelections();
}

void UndoStepRecorder::captureSelections() {
  const Step* next = gesture_.has_value() ? &*gesture_ : nullptr;
  for (auto step = waiting_.rbegin(); step != waiting_.rend(); ++step) {
    captureSelectionBefore(*step);
    if (step->restoreSelection && next != nullptr && next->start->reached &&
        !step->selectionAfter.has_value()) {
      step->selectionAfter = CaptureSelectionOffsets(
          document_, step->selectedAfter.has_value() ? *step->selectedAfter : selection_);
    }
    next = &*step;
  }
  if (gesture_.has_value()) {
    captureSelectionBefore(*gesture_);
  }
}

void UndoStepRecorder::captureSelectionBefore(Step& step) {
  if (step.start->reached && !step.selectionBefore.has_value()) {
    step.selectionBefore = CaptureSelectionOffsets(document_, step.selected);
  }
}

void UndoStepRecorder::absorbFlushedChanges() {
  const AsyncSVGDocument::FlushResult& flush = document_.lastFlushResult();
  if (flush.appliedUndoStep && !absorbedUndoStep_) {
    // INVARIANT: Start again behind an undo or redo step. It changed the text of the changes that
    // were kept until now, and the history has it already.
    absorbedUndoStep_ = true;
    absorbedChanges_ = flush.undoChanges.size();
    startAgainFrom(changes_.size(), document_.sourceText(), document_.paneText());
    return;
  }
  const std::size_t firstMergeable = firstIndexThatMayMerge();
  for (; absorbedChanges_ < flush.undoChanges.size(); ++absorbedChanges_) {
    AppendOrMerge(changes_, firstMergeable, flush.undoChanges[absorbedChanges_]);
  }
}

std::size_t UndoStepRecorder::firstIndexThatMayMerge() const {
  std::size_t result = 0;
  for (const std::weak_ptr<UndoStartState>& open : openStarts_) {
    if (const std::shared_ptr<UndoStartState> start = open.lock()) {
      result = std::max(result, start->changeIndex);
    }
  }
  for (const Step& step : waiting_) {
    result = std::max(result, step.start->changeIndex);
  }
  return result;
}

void UndoStepRecorder::addWaitingStep(Step step) {
  const auto behind = std::find_if(waiting_.begin(), waiting_.end(), [&step](const Step& other) {
    return other.start->commandPosition > step.start->commandPosition;
  });
  waiting_.insert(behind, std::move(step));
  captureSelections();
}

void UndoStepRecorder::forgetOpenStart(const std::shared_ptr<UndoStartState>& start) {
  std::erase_if(openStarts_, [&start](const std::weak_ptr<UndoStartState>& open) {
    return open.expired() || open.lock() == start;
  });
}

std::shared_ptr<UndoStartState> UndoStepRecorder::earliestOpenStart() {
  std::shared_ptr<UndoStartState> earliest;
  std::erase_if(openStarts_, [&earliest](const std::weak_ptr<UndoStartState>& open) {
    const std::shared_ptr<UndoStartState> start = open.lock();
    if (start == nullptr) {
      return true;
    }
    if (start->reached && (earliest == nullptr || start->changeIndex < earliest->changeIndex)) {
      earliest = start;
    }
    return false;
  });
  return earliest;
}

std::vector<UndoTextChange> UndoStepRecorder::changesBetween(const UndoStartState& start,
                                                             const End& end) const {
  if (start.pane == end.pane) {
    return {};
  }
  const std::size_t last = std::min(end.changeIndex, changes_.size());
  const std::size_t first = std::min(start.changeIndex, last);
  std::vector<UndoTextChange> recorded(changes_.begin() + static_cast<std::ptrdiff_t>(first),
                                       changes_.begin() + static_cast<std::ptrdiff_t>(last));
  if (std::string pane(end.pane); RevertChanges(recorded, &pane) && pane == start.pane) {
    return recorded;
  }
  // INVARIANT: Compare the texts if the changes do not lead from one to the other. An edit that did
  // not go through the command queue is not among them.
  if (end.isCurrent) {
    return BuildPaneUndoChanges(document_, recorded, start.source);
  }
  if (std::optional<UndoTextChange> change = computeMinimalUndoTextChange(start.pane, end.pane)) {
    return {*std::move(change)};
  }
  return {};
}

void UndoStepRecorder::recordPart(const std::shared_ptr<UndoStartState>& start, const End& end) {
  std::vector<UndoTextChange> changes = changesBetween(*start, end);
  if (changes.empty()) {
    return;
  }
  const bool isGesture = gesture_.has_value() && gesture_->start == start;
  timeline_.record(isGesture ? std::string_view(gesture_->label) : kPartLabel,
                   UndoStep{.origin = UndoOrigin::Canvas, .changes = std::move(changes)});
}

void UndoStepRecorder::recordStep(const Step& step, const End& end) {
  UndoStep result;
  result.origin = UndoOrigin::Canvas;
  result.changes = changesBetween(*step.start, end);
  if (result.changes.empty()) {
    return;
  }
  if (step.restoreSelection) {
    result.selectionBefore = step.selectionBefore.value_or(std::vector<std::size_t>{});
    result.selectionAfter = step.selectionAfter.has_value()
                                ? *step.selectionAfter
                                : CaptureSelectionOffsets(document_, selection_);
    result.restoreSelection = true;
  }
  timeline_.record(step.label, std::move(result));
}

void UndoStepRecorder::startAgainFrom(std::size_t index, std::string_view source,
                                      std::string_view pane) {
  changes_.erase(changes_.begin(),
                 changes_.begin() + static_cast<std::ptrdiff_t>(std::min(index, changes_.size())));
  for (const std::weak_ptr<UndoStartState>& open : openStarts_) {
    const std::shared_ptr<UndoStartState> start = open.lock();
    if (start == nullptr || !start->reached) {
      continue;
    }
    if (start->changeIndex > index) {
      start->changeIndex -= index;
      continue;
    }
    start->partRecorded |= start->changeIndex < index;
    start->changeIndex = 0;
    if (start->pane != pane) {
      start->pane = std::string(pane);
      if (gesture_.has_value() && gesture_->start == start) {
        gesture_->selectionBefore = CaptureSelectionOffsets(document_, selection_);
      }
    }
    start->source = std::string(source);
  }
}

}  // namespace donner::editor
