#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace donner::editor {

/**
 * One byte-span text replacement in pane-text coordinates.
 */
struct UndoTextChange {
  /// Inclusive byte offset in pane text before this replacement.
  std::size_t offset = 0;
  /// Bytes removed starting at \ref offset.
  std::string oldBytes;
  /// Bytes inserted starting at \ref offset.
  std::string newBytes;

  /// Equality comparison.
  bool operator==(const UndoTextChange& other) const = default;
};

/// Whether an undo step originated from a canvas/DOM mutation or a typed source-pane edit.
enum class UndoOrigin : std::uint8_t {
  /// Canvas, inspector, or tool DOM mutation.
  Canvas,
  /// Direct text edit in the source pane (including edits inside syntax drafts).
  Source,
};

/**
 * Reversible byte-delta step in the unified chronological undo timeline.
 *
 * No element paths or full-document source snapshots are stored; selection is restored by
 * opening-tag byte offset in pane coordinates.
 */
struct UndoStep {
  /// Origin of the edit (decides whether undo routes through accepted-document or pane edit).
  UndoOrigin origin = UndoOrigin::Canvas;

  /// Sequential text changes applied forward (`oldBytes` -> `newBytes`).
  std::vector<UndoTextChange> changes;

  /// Pane-text opening-tag byte offsets of selected elements before this step.
  std::vector<std::size_t> selectionBefore;

  /// Pane-text opening-tag byte offsets of selected elements after this step.
  std::vector<std::size_t> selectionAfter;

  /// Source-pane cursor byte offset before this step (populated for \ref UndoOrigin::Source).
  std::optional<std::size_t> cursorBefore;

  /// Source-pane cursor byte offset after this step (populated for \ref UndoOrigin::Source).
  std::optional<std::size_t> cursorAfter;

  /// When true, applying this step restores \ref selectionAfter even if it is empty.
  bool restoreSelection = false;

  /// Return the inverse step that reverses \ref changes in reverse order and swaps
  /// selection/cursor.
  [[nodiscard]] UndoStep reversed() const;

  /// Equality comparison.
  bool operator==(const UndoStep& other) const = default;
};

/**
 * Compute a single minimal \ref UndoTextChange transforming \p before into \p after, or
 * `std::nullopt` when the strings are identical.
 *
 * @param before Text before the edit.
 * @param after Text after the edit.
 */
[[nodiscard]] std::optional<UndoTextChange> computeMinimalUndoTextChange(std::string_view before,
                                                                         std::string_view after);

/// A single entry in the non-destructive chronological undo timeline.
struct UndoEntry {
  /// Human-readable label (e.g. "Move element", "Edit source").
  std::string label;

  /// Forward byte-delta step recorded for this entry.
  UndoStep step;

  /// If this entry undoes another entry, the index of that entry.
  std::optional<std::size_t> undoOf;
};

/**
 * Non-destructive chronological undo timeline shared by the canvas and the source pane.
 *
 * Uses an Emacs-style undo model: consecutive undos walk backward through the entry list,
 * reversing each entry. Any non-undo action breaks the chain. After a break, subsequent undos
 * traverse the entire list (including previous undo entries), allowing undo-of-undo to re-apply
 * a previously reversed action.
 */
class UndoTimeline {
public:
  /// Begin a multi-flush transaction. Nested calls are ignored (outermost transaction wins).
  void beginTransaction(std::string_view label, UndoOrigin origin = UndoOrigin::Canvas,
                        std::vector<std::size_t> selectionBefore = {});

  /// Append forward byte changes produced inside the currently open transaction.
  void appendTransactionChanges(std::span<const UndoTextChange> changes);

  /// Commit the current transaction if it accumulated at least one change.
  void commitTransaction(std::vector<std::size_t> selectionAfter = {});

  /// Discard the current transaction without recording an entry.
  void abortTransaction();

  /// Whether a transaction is currently open.
  [[nodiscard]] bool inTransaction() const { return pendingTransaction_.has_value(); }

  /// Record a complete single-step action (breaks any active undo chain).
  void record(std::string_view label, UndoStep step);

  /// Coalesce a follow-up source-pane byte change into the latest \ref UndoOrigin::Source entry
  /// (used to keep a single typed word burst as one undo step).
  bool appendToLatestSourceEntry(UndoTextChange change, std::optional<std::size_t> cursorAfter);

  /// Undo the next entry in the current undo chain. Returns the reversed \ref UndoStep the caller
  /// should apply, or `std::nullopt` if there is nothing to undo.
  std::optional<UndoStep> undo();

  /// Redo the most recently undone entry. Returns the \ref UndoStep the caller should apply, or
  /// `std::nullopt` if there is nothing to redo.
  std::optional<UndoStep> redo();

  /// Discard the synthetic entry appended by the most recent \ref undo or \ref redo when applying
  /// it failed, while keeping the history cursor moved past the mismatched step.
  void skipFailedHistoryStep();

  /// Default retained byte budget across all entries in the timeline (64 MiB).
  static constexpr std::size_t kDefaultMaxHistoryBytes = 64u * 1024u * 1024u;

  /// Configure the maximum retained bytes across all entries in the timeline.
  void setMaxHistoryBytes(std::size_t maxBytes);

  /// Current retained byte footprint of all entries in the timeline.
  [[nodiscard]] std::size_t retainedBytes() const { return retainedBytes_; }

  /// Whether there is an entry to undo (either in the current chain or by starting a new one).
  [[nodiscard]] bool canUndo() const;

  /// Whether the most recent undo operation can be redone.
  [[nodiscard]] bool canRedo() const;

  /// The label of the entry that would be undone next.
  [[nodiscard]] std::optional<std::string_view> nextUndoLabel() const;

  /// Number of entries in the timeline.
  [[nodiscard]] std::size_t entryCount() const { return entries_.size(); }

  /// Counter that changes whenever the history does: an entry is recorded, undone or redone, or
  /// the history is cleared.
  [[nodiscard]] std::uint64_t revision() const { return revision_; }

  /// Break the current undo chain (called on any non-undo user action).
  void breakUndoChain();

  /// Clear all history.
  void clear();

private:
  static constexpr std::size_t kCursorExhausted = static_cast<std::size_t>(-1);

  std::vector<UndoEntry> entries_;

  struct PendingTransaction {
    std::string label;
    UndoStep step;
  };
  std::optional<PendingTransaction> pendingTransaction_;

  struct HistoryTransitionBackup {
    bool inUndoChain = false;
    std::size_t undoCursor = 0;
    std::size_t chainStart = 0;
    bool isUndo = false;  ///< Whether the step was an \ref undo, not a \ref redo.
  };

  void enforceHistoryByteLimit();

  bool inUndoChain_ = false;
  std::size_t undoCursor_ = 0;  ///< Entry index being reversed during the chain.
  std::size_t chainStart_ = 0;  ///< `entries_.size()` when the chain started.
  std::vector<std::size_t> redoStack_;
  std::uint64_t revision_ = 0;
  std::size_t maxHistoryBytes_ = kDefaultMaxHistoryBytes;
  std::size_t retainedBytes_ = 0;
  std::optional<HistoryTransitionBackup> lastTransitionBackup_;
};

}  // namespace donner::editor
