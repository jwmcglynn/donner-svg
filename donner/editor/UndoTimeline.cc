#include "donner/editor/UndoTimeline.h"

#include <algorithm>
#include <utility>

namespace donner::editor {

UndoStep UndoStep::reversed() const {
  UndoStep inv;
  inv.origin = origin;
  inv.changes.reserve(changes.size());
  for (auto it = changes.rbegin(); it != changes.rend(); ++it) {
    inv.changes.push_back(UndoTextChange{
        .offset = it->offset,
        .oldBytes = it->newBytes,
        .newBytes = it->oldBytes,
    });
  }
  inv.selectionBefore = selectionAfter;
  inv.selectionAfter = selectionBefore;
  inv.cursorBefore = cursorAfter;
  inv.cursorAfter = cursorBefore;
  return inv;
}

std::optional<UndoTextChange> computeMinimalUndoTextChange(std::string_view before,
                                                           std::string_view after) {
  if (before == after) {
    return std::nullopt;
  }

  std::size_t prefix = 0;
  const std::size_t commonLimit = std::min(before.size(), after.size());
  while (prefix < commonLimit && before[prefix] == after[prefix]) {
    ++prefix;
  }

  std::size_t suffix = 0;
  while (suffix < before.size() - prefix && suffix < after.size() - prefix &&
         before[before.size() - suffix - 1u] == after[after.size() - suffix - 1u]) {
    ++suffix;
  }

  return UndoTextChange{
      .offset = prefix,
      .oldBytes = std::string(before.substr(prefix, before.size() - prefix - suffix)),
      .newBytes = std::string(after.substr(prefix, after.size() - prefix - suffix)),
  };
}

void UndoTimeline::beginTransaction(std::string_view label, UndoOrigin origin,
                                    std::vector<std::size_t> selectionBefore) {
  if (pendingTransaction_.has_value()) {
    return;  // Nested - outermost wins.
  }
  UndoStep step;
  step.origin = origin;
  step.selectionBefore = std::move(selectionBefore);
  pendingTransaction_ = PendingTransaction{std::string(label), std::move(step)};
}

void UndoTimeline::appendTransactionChanges(std::span<const UndoTextChange> changes) {
  if (!pendingTransaction_.has_value()) {
    return;
  }
  pendingTransaction_->step.changes.insert(pendingTransaction_->step.changes.end(), changes.begin(),
                                           changes.end());
}

void UndoTimeline::commitTransaction(std::vector<std::size_t> selectionAfter) {
  if (!pendingTransaction_.has_value()) {
    return;
  }
  PendingTransaction pending = std::move(*pendingTransaction_);
  pendingTransaction_.reset();
  if (pending.step.changes.empty()) {
    return;
  }
  pending.step.selectionAfter = std::move(selectionAfter);
  record(pending.label, std::move(pending.step));
}

void UndoTimeline::abortTransaction() {
  pendingTransaction_.reset();
}

void UndoTimeline::record(std::string_view label, UndoStep step) {
  breakUndoChain();
  entries_.push_back(UndoEntry{
      .label = std::string(label),
      .step = std::move(step),
  });
  redoStack_.clear();
  ++revision_;
}

std::optional<UndoStep> UndoTimeline::undo() {
  if (!canUndo()) {
    return std::nullopt;
  }
  ++revision_;

  if (!inUndoChain_) {
    inUndoChain_ = true;
    chainStart_ = entries_.size();
    undoCursor_ = chainStart_ - 1u;
  }

  // Copy before appending so reallocation cannot invalidate references.
  const std::size_t cursorAtEntry = undoCursor_;
  const UndoEntry targetCopy = entries_[cursorAtEntry];
  UndoStep reversedStep = targetCopy.step.reversed();

  entries_.push_back(UndoEntry{
      .label = "Undo: " + targetCopy.label,
      .step = reversedStep,
      .undoOf = cursorAtEntry,
  });
  redoStack_.push_back(entries_.size() - 1u);

  if (undoCursor_ == 0u) {
    undoCursor_ = kCursorExhausted;
  } else {
    --undoCursor_;
  }

  return reversedStep;
}

std::optional<UndoStep> UndoTimeline::redo() {
  if (!canRedo()) {
    return std::nullopt;
  }
  ++revision_;

  const std::size_t redoEntryIndex = redoStack_.back();
  redoStack_.pop_back();
  if (redoEntryIndex >= entries_.size()) {
    return std::nullopt;
  }

  const UndoEntry targetCopy = entries_[redoEntryIndex];
  UndoStep reappliedStep = targetCopy.step.reversed();
  entries_.push_back(UndoEntry{
      .label = "Redo: " + targetCopy.label,
      .step = reappliedStep,
      .undoOf = redoEntryIndex,
  });

  inUndoChain_ = false;
  return reappliedStep;
}

bool UndoTimeline::canUndo() const {
  if (inUndoChain_) {
    return undoCursor_ != kCursorExhausted;
  }
  return !entries_.empty();
}

bool UndoTimeline::canRedo() const {
  return !redoStack_.empty();
}

std::optional<std::string_view> UndoTimeline::nextUndoLabel() const {
  if (!canUndo()) {
    return std::nullopt;
  }
  if (inUndoChain_) {
    return entries_[undoCursor_].label;
  }
  return entries_.back().label;
}

void UndoTimeline::clear() {
  ++revision_;
  entries_.clear();
  pendingTransaction_.reset();
  inUndoChain_ = false;
  undoCursor_ = 0;
  chainStart_ = 0;
  redoStack_.clear();
}

void UndoTimeline::breakUndoChain() {
  inUndoChain_ = false;
}

}  // namespace donner::editor
