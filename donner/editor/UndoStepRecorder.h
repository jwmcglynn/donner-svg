#pragma once
/// @file

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/editor/AsyncSVGDocument.h"
#include "donner/editor/UndoTimeline.h"
#include "donner/svg/SVGElement.h"

namespace donner::editor {

/// State of an \ref UndoStart. Used by \ref UndoStepRecorder only.
struct UndoStartState {
  /// Position in the command queue. The commands of the step are behind it.
  std::uint64_t commandPosition = 0;
  /// True once every command in front of \ref commandPosition was applied. The other members have
  /// no value before that.
  bool reached = false;
  /// Accepted source text at the start.
  std::string source;
  /// Text of the source pane at the start.
  std::string pane;
  /// Number of changes in the recorder's list at the start.
  std::size_t changeIndex = 0;
  /// True if earlier changes of the edit are not kept for its step any more, because they are in a
  /// step of their own.
  bool partRecorded = false;
};

/**
 * The place where the edit of an undo step starts: behind the edits that are applied or queued when
 * \ref UndoStepRecorder::start returns it.
 *
 * Take it before the first command of the edit is queued. A tool keeps it for as long as its edit
 * goes on.
 */
class UndoStart {
public:
  /// A start that records nothing.
  UndoStart() = default;

  /// Whether an earlier part of the edit is an undo step of its own already, because another edit,
  /// such as typed text, came in between.
  [[nodiscard]] bool partRecorded() const { return state_ != nullptr && state_->partRecorded; }

private:
  friend class UndoStepRecorder;
  explicit UndoStart(std::shared_ptr<UndoStartState> state) : state_(std::move(state)) {}

  std::shared_ptr<UndoStartState> state_;
};

/**
 * Turns the edits that go through the command queue into steps of the undo history.
 *
 * Each step has the changes of the commands between its \ref UndoStart and the start of the next
 * step. Steps can therefore wait together until the renderer releases the document: none replaces
 * another one, and none takes the changes of another one. An edit that is still going on when
 * another edit is recorded is divided, so that the history has all changes in the order in which
 * they were made.
 */
class UndoStepRecorder {
public:
  /// Create a recorder. All objects must outlive it.
  ///
  /// @param document Document whose commands are recorded.
  /// @param timeline History that gets the steps.
  /// @param selection The current selection.
  /// @param queuedSelection Selection that the queued commands lead to, if they change it.
  UndoStepRecorder(AsyncSVGDocument& document, UndoTimeline& timeline,
                   const std::vector<svg::SVGElement>& selection,
                   const std::optional<std::vector<svg::SVGElement>>& queuedSelection)
      : document_(document),
        timeline_(timeline),
        selection_(selection),
        queuedSelection_(queuedSelection) {}

  /// Start an edit here. Returns a start that records nothing while a gesture is open, because the
  /// gesture records all edits as one step.
  [[nodiscard]] UndoStart start();

  /**
   * Record the edit from \p start until now as one step. Use a start for one step only. The step
   * waits until the queued commands are applied, and nothing is recorded if they leave the text as
   * it was. Does nothing while a gesture is open.
   *
   * @param label Label of the step.
   * @param start Where the edit starts.
   * @param selectionBefore Elements that undo selects, or `std::nullopt` if undo and redo leave the
   * selection alone.
   */
  void record(std::string label, const UndoStart& start,
              std::optional<std::vector<svg::SVGElement>> selectionBefore);

  /// Open a gesture, which records all edits until \ref endGesture as one step. Does nothing if one
  /// is open.
  void beginGesture(std::string label);

  /// Close the open gesture and record its step.
  void endGesture();

  /// What a cancelled gesture changed.
  struct CancelledGesture {
    /// Changes that were applied. Empty if the text is as it was.
    std::vector<UndoTextChange> changes;
    /// Elements that were selected when the gesture began.
    std::vector<svg::SVGElement> selected;
    /// Places of these elements in the pane, or `std::nullopt` if no command of the gesture was
    /// applied.
    std::optional<std::vector<std::size_t>> selectionBefore;
  };

  /// Close the open gesture without a step, and drop its queued commands.
  [[nodiscard]] std::optional<CancelledGesture> cancelGesture();

  /// Rename the open gesture, if there is one.
  void relabelGesture(std::string label);

  /// Whether a gesture is open.
  [[nodiscard]] bool gestureOpen() const { return gesture_.has_value(); }

  /// Whether a step waits for its commands to be applied.
  [[nodiscard]] bool hasWaitingSteps() const { return !waiting_.empty(); }

  /// Apply the queued commands to the document. \ref recordWaitingSteps must follow, once the
  /// selection is up to date.
  ///
  /// @return Whether a command was applied.
  bool flushDocument();

  /// Record the steps whose commands were applied. Does nothing while commands are queued.
  void recordWaitingSteps();

  /**
   * Note that an edit which did not go through the command queue changed the pane. An edit that is
   * still going on gets a step for its changes until then, and goes on behind it. Call this before
   * the other edit is recorded in the history.
   *
   * @param edit Changes of the other edit, which are in the pane already.
   */
  void divideAtOtherEdit(std::span<const UndoTextChange> edit);

  /// Record what an edit that is still going on changed until now as a step, before an undo or
  /// redo. The edit goes on behind it. Does nothing while commands are queued.
  void recordOpenEdits();

  /// Note that another document was opened by a queued command.
  void documentReplaced();

  /// Forget all steps that wait, and the open gesture. An edit that is still going on starts again
  /// at the current text.
  void reset();

private:
  /// A step that waits, or the open gesture.
  struct Step {
    std::string label;
    std::shared_ptr<UndoStartState> start;
    /// Elements that undo selects.
    std::vector<svg::SVGElement> selected;
    /// Elements that redo selects, if another edit started while the commands of this one were
    /// still queued.
    std::optional<std::vector<svg::SVGElement>> selectedAfter;
    /// Whether undo and redo change the selection.
    bool restoreSelection = false;
    /// Places in the pane of \ref selected, once the start is reached.
    std::optional<std::vector<std::size_t>> selectionBefore;
    /// Places in the pane of the elements selected after the step, if another step follows it.
    std::optional<std::vector<std::size_t>> selectionAfter;
  };

  /// The text and the changes where a step ends.
  struct End {
    std::string_view pane;
    std::size_t changeIndex = 0;
    /// True if the document has this text now.
    bool isCurrent = false;
  };

  /// Create a start behind the queued commands.
  std::shared_ptr<UndoStartState> newStart();
  /// Give \p start the current text.
  void reach(UndoStartState& start);
  /// Give the current text to the starts that wait and are not behind \p commandPosition.
  void reachStarts(std::uint64_t commandPosition);
  /// Note the selection of the steps that start or end here.
  void captureSelections();
  void captureSelectionBefore(Step& step);
  /// Take the changes that the current flush made since the last call.
  void absorbFlushedChanges();
  /// Index of the first change that a later one may be merged into. Changes in front of it belong
  /// to an edit before the last start.
  [[nodiscard]] std::size_t firstIndexThatMayMerge() const;
  void addWaitingStep(Step step);
  void forgetOpenStart(const std::shared_ptr<UndoStartState>& start);
  /// The first start of an edit that is not recorded yet, or null.
  [[nodiscard]] std::shared_ptr<UndoStartState> earliestOpenStart();
  /// Changes of the pane from \p start to \p end.
  [[nodiscard]] std::vector<UndoTextChange> changesBetween(const UndoStartState& start,
                                                           const End& end) const;
  /// Record the part up to \p end of an edit that is still going on.
  void recordPart(const std::shared_ptr<UndoStartState>& start, const End& end);
  void recordStep(const Step& step, const End& end);
  /// Record all steps that wait. The last one ends at \p lastEnd, or where the open gesture starts.
  void recordWaitingStepsUntil(const End& lastEnd);
  /// Drop the changes in front of \p index, and let the open edits that started there start again
  /// at \p index, where the document had \p source and the pane had \p pane.
  void startAgainFrom(std::size_t index, std::string_view source, std::string_view pane);

  AsyncSVGDocument& document_;
  UndoTimeline& timeline_;
  const std::vector<svg::SVGElement>& selection_;
  const std::optional<std::vector<svg::SVGElement>>& queuedSelection_;

  /// Starts of the edits that are not recorded yet, with the gesture's. An edit that its tool gave
  /// up has expired.
  std::vector<std::weak_ptr<UndoStartState>> openStarts_;
  /// Steps that wait for their commands, in the order of their starts.
  std::vector<Step> waiting_;
  std::optional<Step> gesture_;
  /// Changes that commands made in the pane and that no step has yet, in order.
  std::vector<UndoTextChange> changes_;
  /// Number of changes of the current flush that are in \ref changes_ already.
  std::size_t absorbedChanges_ = 0;
  /// True once \ref changes_ takes the undo step into account that the current flush applied.
  bool absorbedUndoStep_ = false;
};

}  // namespace donner::editor
