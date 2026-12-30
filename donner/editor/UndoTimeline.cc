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
  inv.restoreSelection = restoreSelection;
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

namespace {

std::size_t EntryByteSize(const UndoEntry& entry) {
  std::size_t bytes = entry.label.size();
  for (const UndoTextChange& change : entry.step.changes) {
    bytes += change.oldBytes.size() + change.newBytes.size();
  }
  bytes +=
      (entry.step.selectionBefore.size() + entry.step.selectionAfter.size()) * sizeof(std::size_t);
  return bytes;
}

}  // namespace

void UndoTimeline::setMaxHistoryBytes(std::size_t maxBytes) {
  maxHistoryBytes_ = maxBytes;
  enforceHistoryByteLimit();
}

void ShiftEntryIndicesAfterDrop(std::vector<UndoEntry>& entries,
                                std::vector<std::size_t>& redoStack, std::size_t dropCount) {
  for (UndoEntry& entry : entries) {
    if (!entry.undoOf.has_value()) {
      continue;
    }
    if (*entry.undoOf >= dropCount) {
      *entry.undoOf -= dropCount;
    } else {
      entry.undoOf.reset();
    }
  }
  std::erase_if(redoStack, [dropCount](std::size_t idx) { return idx < dropCount; });
  for (std::size_t& idx : redoStack) {
    idx -= dropCount;
  }
}

void UndoTimeline::enforceHistoryByteLimit() {
  std::size_t dropCount = 0;
  while (entries_.size() - dropCount > 1u && retainedBytes_ > maxHistoryBytes_) {
    retainedBytes_ -= EntryByteSize(entries_[dropCount]);
    ++dropCount;
  }
  if (dropCount == 0u) {
    return;
  }
  entries_.erase(entries_.begin(), entries_.begin() + static_cast<std::ptrdiff_t>(dropCount));
  ShiftEntryIndicesAfterDrop(entries_, redoStack_, dropCount);
  const auto shiftChain = [dropCount](std::size_t& chainStart, std::size_t& undoCursor) {
    chainStart = chainStart > dropCount ? chainStart - dropCount : 0u;
    if (undoCursor != kCursorExhausted) {
      undoCursor = undoCursor >= dropCount ? undoCursor - dropCount : kCursorExhausted;
    }
  };
  if (inUndoChain_) {
    shiftChain(chainStart_, undoCursor_);
  }
  // INVARIANT: Keep the backup. The step of an undo or redo can still fail, and then its entry must
  // go away.
  if (lastTransitionBackup_.has_value() && lastTransitionBackup_->inUndoChain) {
    shiftChain(lastTransitionBackup_->chainStart, lastTransitionBackup_->undoCursor);
  }
}

void UndoTimeline::record(std::string_view label, UndoStep step) {
  breakUndoChain();
  lastTransitionBackup_.reset();
  UndoEntry entry{
      .label = std::string(label),
      .step = std::move(step),
  };
  retainedBytes_ += EntryByteSize(entry);
  entries_.push_back(std::move(entry));
  redoStack_.clear();
  enforceHistoryByteLimit();
  ++revision_;
}

bool UndoTimeline::appendToLatestSourceEntry(UndoTextChange change,
                                             std::optional<std::size_t> cursorAfter) {
  if (inUndoChain_ || entries_.empty() || entries_.back().step.origin != UndoOrigin::Source ||
      entries_.back().undoOf.has_value()) {
    return false;
  }
  retainedBytes_ += change.oldBytes.size() + change.newBytes.size();
  entries_.back().step.changes.push_back(std::move(change));
  if (cursorAfter.has_value()) {
    entries_.back().step.cursorAfter = cursorAfter;
  }
  lastTransitionBackup_.reset();
  enforceHistoryByteLimit();
  ++revision_;
  return true;
}

std::optional<UndoStep> UndoTimeline::undo() {
  if (!canUndo()) {
    return std::nullopt;
  }
  lastTransitionBackup_ = HistoryTransitionBackup{
      .inUndoChain = inUndoChain_,
      .undoCursor = undoCursor_,
      .chainStart = chainStart_,
      .isUndo = true,
  };
  ++revision_;

  if (!inUndoChain_) {
    inUndoChain_ = true;
    chainStart_ = entries_.size();
    undoCursor_ = chainStart_ - 1u;
  }

  // INVARIANT: Copy the entry before push_back(), which can move the storage of entries_.
  const std::size_t cursorAtEntry = undoCursor_;
  const UndoEntry targetCopy = entries_[cursorAtEntry];
  UndoStep reversedStep = targetCopy.step.reversed();

  UndoEntry undoEntry{
      .label = "Undo: " + targetCopy.label,
      .step = reversedStep,
      .undoOf = cursorAtEntry,
  };
  retainedBytes_ += EntryByteSize(undoEntry);
  entries_.push_back(std::move(undoEntry));
  redoStack_.push_back(entries_.size() - 1u);

  if (undoCursor_ == 0u) {
    undoCursor_ = kCursorExhausted;
  } else {
    --undoCursor_;
  }
  enforceHistoryByteLimit();

  return reversedStep;
}

std::optional<UndoStep> UndoTimeline::redo() {
  if (!canRedo()) {
    return std::nullopt;
  }
  lastTransitionBackup_ = HistoryTransitionBackup{
      .inUndoChain = inUndoChain_,
      .undoCursor = undoCursor_,
      .chainStart = chainStart_,
      .isUndo = false,
  };
  ++revision_;

  const std::size_t redoEntryIndex = redoStack_.back();
  redoStack_.pop_back();
  if (redoEntryIndex >= entries_.size()) {
    lastTransitionBackup_.reset();
    return std::nullopt;
  }

  const UndoEntry targetCopy = entries_[redoEntryIndex];
  UndoStep reappliedStep = targetCopy.step.reversed();
  UndoEntry redoEntry{
      .label = "Redo: " + targetCopy.label,
      .step = reappliedStep,
      .undoOf = redoEntryIndex,
  };
  retainedBytes_ += EntryByteSize(redoEntry);
  entries_.push_back(std::move(redoEntry));

  if (targetCopy.undoOf.has_value()) {
    inUndoChain_ = true;
    undoCursor_ = *targetCopy.undoOf;
  } else {
    inUndoChain_ = false;
  }
  enforceHistoryByteLimit();
  return reappliedStep;
}

void UndoTimeline::skipFailedHistoryStep() {
  if (!lastTransitionBackup_.has_value() || entries_.empty()) {
    return;
  }
  retainedBytes_ -= EntryByteSize(entries_.back());
  entries_.pop_back();
  if (lastTransitionBackup_->isUndo) {
    redoStack_.pop_back();
  } else {
    inUndoChain_ = lastTransitionBackup_->inUndoChain;
    undoCursor_ = lastTransitionBackup_->undoCursor;
    chainStart_ = lastTransitionBackup_->chainStart;
  }
  lastTransitionBackup_.reset();
  ++revision_;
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
  retainedBytes_ = 0;
  lastTransitionBackup_.reset();
}

void UndoTimeline::breakUndoChain() {
  inUndoChain_ = false;
}

}  // namespace donner::editor
