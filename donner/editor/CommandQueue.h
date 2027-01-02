#pragma once
/// @file
///
/// `CommandQueue` is the per-frame queued-command seam described in
/// \ref EditorArchitecture. It accumulates canvas, tool, application, and
/// full-document-replacement commands on the UI thread and coalesces them.
/// Incremental source-pane edits use
/// `AsyncSVGDocument::applySourceEdit()` instead of this queue.
///
/// Coalescing rules (rule 3 is applied in `push()`, the others in `flush()`):
///
/// 1. `ReplaceDocument` is exclusive: it drops every command queued before
///    it (their entity references would be invalidated by the re-parse).
///    Commands queued *after* a `ReplaceDocument` apply against the new
///    document.
/// 2. `SetTransform` collapses by entity: multiple `SetTransform` commands
///    targeting the same `Entity` flush as a single command carrying the
///    most recent transform. A drag that produces 60 mouse-move
///    `SetTransform` commands per second flushes as a single
///    `setTransform()` call.
/// 3. `SetAttribute` collapses in the same way, by element and qualified
///    attribute name, up to a removal of the attribute. This happens as soon as
///    a command is pushed: a value can be as long as the document, and a slow
///    render can hold the flush back for many mouse-moves.
/// 4. `InsertElement` and `DeleteElement` are structural and are never
///    coalesced.
/// 5. No reordering across commands targeting different entities.
///    Coalescing only collapses redundant writes.
/// 6. Commands on both sides of a `split()` are not coalesced, so that the
///    changes of an undo step stay apart from those of the next one.
///
/// The queue is **UI-thread-only**. The render thread reads the shared live
/// document under ConcurrentDom access guards, never through this queue.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/editor/EditorCommand.h"

namespace donner::editor {

/// Ordered queue of editor commands awaiting document access.
class CommandQueue {
public:
  /// A place between two commands, see \ref split.
  struct Split {
    /// Position that \ref split returned.
    std::uint64_t position = 0;
    /// Number of effective commands in front of it.
    std::size_t commandIndex = 0;
  };

  /// Outcome of flushing pending editor commands.
  struct FlushResult {
    std::vector<EditorCommand> effectiveCommands;

    /// True when any ReplaceDocument was drained from the raw pending batch.
    bool hadReplaceDocument = false;

    /// The splits of the batch, in order.
    std::vector<Split> splits;
  };

  /// Push a command onto the queue. UI thread only. A `SetAttribute` command replaces the queued
  /// one for the same attribute.
  void push(EditorCommand command);

  /// Position behind the last command. It counts every command that was ever queued, except those
  /// that \ref dropFrom took back.
  [[nodiscard]] std::uint64_t endPosition() const { return firstPosition_ + pending_.size(); }

  /// Keep the commands that are queued now apart from later ones.
  /// @return Position of the split, for \ref FlushResult::splits.
  std::uint64_t split();

  /// Drop the queued commands at \p position and behind it.
  void dropFrom(std::uint64_t position);

  /// Return the latest queued style declaration list for an element, if one exists.
  /// A queued style removal returns an empty list. Commands before document replacement are
  /// ignored.
  /// @param element Element whose pending style is needed for another property edit.
  [[nodiscard]] std::optional<std::string> pendingStyleAttribute(
      const svg::SVGElement& element) const;

  /// Drain and coalesce the pending commands. Returns the effective set of
  /// commands to apply, in the order the application should issue them.
  /// After `flush()` returns, the queue is empty.
  ///
  /// `flush()` is called once per frame at the start of the main loop.
  [[nodiscard]] FlushResult flush();

  /// Whether the queue currently holds any pending commands. Useful for
  /// frame-skip optimizations (no need to re-render if nothing changed).
  [[nodiscard]] bool empty() const { return pending_.empty(); }

  /// Number of commands currently pending. `flush()` coalesces further, so this
  /// is not the effective count.
  [[nodiscard]] std::size_t size() const { return pending_.size(); }

  /// Drop everything pending without applying. Useful for tests and for the
  /// "abort drag" cancel path.
  void clear() { dropFrom(0); }

private:
  /// Element, namespace prefix and name of an attribute.
  using AttributeKey = std::tuple<Entity, std::string, std::string>;

  std::deque<EditorCommand> pending_;
  /// Index in \ref pending_ of the `SetAttribute` command that a later one for the same attribute
  /// replaces.
  std::map<AttributeKey, std::size_t> replaceableAttributes_;
  /// Position of the first pending command.
  std::uint64_t firstPosition_ = 0;
  /// Positions of the splits that are not flushed yet, in order.
  std::vector<std::uint64_t> splits_;
};

}  // namespace donner::editor
