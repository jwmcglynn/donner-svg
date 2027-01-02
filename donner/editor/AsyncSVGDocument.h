#pragma once
/// @file
///
/// `AsyncSVGDocument` is the editor-owned wrapper around `svg::SVGDocument`.
/// It gates canvas, tool, and application mutations through the `CommandQueue`,
/// applies incremental source-pane edits through a separate guarded seam, and
/// provides the snapshot hand-off to the render thread.
///
/// The editor now renders on a dedicated `RenderWorker` thread. The worker
/// shares the live document registry under ConcurrentDom access guards, while
/// frame-version and document-generation counters let the UI discard stale
/// results.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "donner/base/EcsRegistry.h"
#include "donner/base/ParseDiagnostic.h"
#include "donner/base/ParseResult.h"
#include "donner/base/ParseWarningSink.h"
#include "donner/base/RcString.h"
#include "donner/base/Utils.h"
#include "donner/base/xml/XMLDocument.h"
#include "donner/base/xml/XMLParser.h"
#include "donner/editor/CommandQueue.h"
#include "donner/script/ScriptLimits.h"
#include "donner/svg/DonnerController.h"
#include "donner/svg/SVGDocument.h"
#include "donner/svg/source/SourceView.h"

namespace donner::editor {

/// All changes that one command made in the source pane's text, in the order in which it made them.
using SourceDeltasOfCommand = std::vector<svg::source::SourceByteDelta>;

/// Wraps an `svg::SVGDocument` and the editor's per-frame command queue.
///
/// Lifetime: owned by `EditorApp` (one per editor session). All public
/// methods must be called from the UI thread; the only thread-safe
/// operation is `currentFrameVersion()` which the render thread can poll.
class AsyncSVGDocument {
public:
  /// Outcome of applying queued document mutations.
  struct FlushResult {
    bool appliedCommands = false;
    /// True only when every applied command changed an element transform. An overlay guide captured
    /// before a drag may be safely projected through these version advances without rereading clip
    /// resources; any other edit invalidates that immutable guide cache.
    bool onlyTransformCommands = false;
    bool replacedDocument = false;
    /// A failed replacement batch restored its exact pre-command source.
    bool rolledBackReplacementBatch = false;
    /// A prior command in this flush still changed source before that rollback.
    bool hadPriorAppliedCommandsOnRollback = false;
    /// True when at least one flushed command removed an element from the live document.
    bool removedElements = false;
    /// Entities whose existing rendered pixels may have changed because of an incremental command.
    std::vector<Entity> cacheInvalidatedElements;
    /// Newly pasted elements to select after a DOM-first `PasteShapes` command.
    std::vector<svg::SVGElement> pastedElements;
    /// Why a `PasteShapes` command was refused; empty when none was. Set even when the flush
    /// applied nothing.
    std::string pasteError;
    /// Changes of the source, in the order in which they were made.
    std::vector<svg::source::SourceByteDelta> sourceDeltas;
    /// Pane-space forward byte changes emitted by undo-recording commands in this flush.
    std::vector<UndoTextChange> undoChanges;
    /// Selection opening-tag pane offsets to restore when an `ApplyUndoStep` command ran.
    std::optional<std::vector<std::size_t>> undoSelectionAfter;
    /// Source-pane cursor byte offset to restore when an `ApplyUndoStep` command ran.
    std::optional<std::size_t> undoCursorAfter;
    /// True when the source pane should mirror `paneText()` directly (e.g. after undo/redo).
    bool forceWholeSourceMirror = false;
    /// True when an `ApplyUndoStep` command ran during this flush.
    bool appliedUndoStep = false;
    /// True when an `ApplyUndoStep` command failed `oldBytes` verification or was refused.
    bool undoStepFailed = false;
  };

  AsyncSVGDocument();
  ~AsyncSVGDocument() = default;

  AsyncSVGDocument(const AsyncSVGDocument&) = delete;
  AsyncSVGDocument& operator=(const AsyncSVGDocument&) = delete;
  AsyncSVGDocument(AsyncSVGDocument&&) = delete;
  AsyncSVGDocument& operator=(AsyncSVGDocument&&) = delete;

  /// Replace the inner document by attaching a \ref svg::source::SourceView.
  /// Clears any pending commands - they would reference now-invalid entities.
  /// Bumps the frame version.
  void setDocument(svg::SVGDocument document);

  /// Replace the inner document with an already-opened \ref svg::source::SourceView.
  void setDocument(svg::source::SourceView sourceView);

  /// Whether a document has been loaded yet.
  [[nodiscard]] bool hasDocument() const { return sourceView_.has_value(); }

  /// Direct access to the inner document. UI thread only. The render thread
  /// should hold the snapshot returned by `acquireRenderSnapshot()` instead.
  [[nodiscard]] svg::SVGDocument& document() UTILS_LIFETIME_BOUND {
    return sourceView_->document();
  }

  /// Return the current parsed SVG document under the caller's document-access policy.
  [[nodiscard]] const svg::SVGDocument& document() const UTILS_LIFETIME_BOUND {
    return sourceView_->document();
  }

  /// Whether a live \ref svg::source::SourceView is attached (always true when `hasDocument()`).
  [[nodiscard]] bool hasSourceView() const { return sourceView_.has_value(); }

  /// Mutable access to the owned \ref svg::source::SourceView. UI thread only.
  [[nodiscard]] svg::source::SourceView& sourceView() UTILS_LIFETIME_BOUND { return *sourceView_; }

  /// Const access to the owned \ref svg::source::SourceView. UI thread only.
  [[nodiscard]] const svg::source::SourceView& sourceView() const UTILS_LIFETIME_BOUND {
    return *sourceView_;
  }

  /// Accepted source text matching the live document tree byte-for-byte.
  [[nodiscard]] std::string_view sourceText() const UTILS_LIFETIME_BOUND {
    return sourceView_.has_value() ? sourceView_->sourceText() : std::string_view();
  }

  /// Monotonic source revision maintained by \ref svg::source::SourceView.
  [[nodiscard]] std::uint64_t sourceVersion() const {
    return sourceView_.has_value() ? sourceView_->sourceVersion() : 0u;
  }

  /// Source-pane text including any unaccepted drafts and preserved trailing newline.
  [[nodiscard]] std::string paneText() const {
    return sourceView_.has_value() ? sourceView_->paneText() : std::string();
  }

  /// True when at least one malformed source draft is pending.
  [[nodiscard]] bool hasDrafts() const {
    return sourceView_.has_value() && sourceView_->hasDrafts();
  }

  /// The edits that replace each draft in \ref paneText with the text that the document has there.
  /// They are in the order of the text, and all offsets are in \ref paneText.
  [[nodiscard]] std::vector<svg::source::SourceEdit> editsToSourceText() const;

  /// True when any pending source draft exceeded a resource limit (blocks saving).
  [[nodiscard]] bool hasLimitError() const {
    return lastEditExceededLimit_ || (sourceView_.has_value() && sourceView_->hasLimitError());
  }

  /// Typed failure classification from the most recent \ref applySourceEdit call.
  [[nodiscard]] svg::source::SourceEditFailureReason lastSourceEditFailureReason() const {
    return lastSourceEditFailureReason_;
  }

  /// True when the most recent \ref applySourceEdit call stored a draft.
  [[nodiscard]] bool lastSourceEditKeptAsDraft() const { return lastSourceEditKeptAsDraft_; }

  /// The document that the canvas shows: the copy that \ref startPreview made, or \ref document.
  [[nodiscard]] svg::SVGDocument& presentedDocument() UTILS_LIFETIME_BOUND {
    return preview_ ? preview_->document : sourceView_->document();
  }

  /// \overload
  [[nodiscard]] const svg::SVGDocument& presentedDocument() const UTILS_LIFETIME_BOUND {
    return preview_ ? preview_->document : sourceView_->document();
  }

  /**
   * Start to play the document. If it has scripts, and Donner was built with scripting, they run in
   * a copy of the document until \ref endPreview. The functions for animations
   * below then apply to the copy, so scripts never change the user's document. A document without
   * scripts gets no copy.
   *
   * The copy counts as another document: \ref documentGeneration changes when it starts and ends,
   * and its elements are not those of \ref document.
   */
  void startPreview();

  /// Set what the scripts of the next \ref startPreview can use. The default limits measure real
  /// time, so a busy computer can end a script that does little.
  void setPreviewScriptLimits(const script::ScriptLimits& limits) { previewScriptLimits_ = limits; }

  /// End what \ref startPreview started, and throw the copy away.
  void endPreview();

  /// Whether \ref presentedDocument is a copy that runs scripts.
  [[nodiscard]] bool isPreviewCopyPresented() const { return preview_.has_value(); }

  /// The error of the scripts to show to the user: the one that stopped them, or else the last one
  /// since \ref startPreview. Empty if there was none. A script writes the text of its exceptions.
  [[nodiscard]] const std::optional<ParseDiagnostic>& previewScriptError() const
      UTILS_LIFETIME_BOUND {
    return previewScriptError_;
  }

  /**
   * Send the DOM events for an action of a pointer to the copy that runs scripts. This thread must
   * not hold access to the copy.
   *
   * @pre \ref isPreviewCopyPresented
   * @param action What the pointer did.
   * @param point Position in document coordinates.
   * @param input The pointer and its buttons.
   * @param target What was at the position in the frame that the user saw.
   */
  svg::DonnerController::PointerEventResult dispatchPreviewPointer(
      svg::DonnerController::PointerAction action, const Vector2d& point,
      const svg::DonnerController::PointerInput& input,
      const std::optional<svg::DonnerController::PointerTarget>& target);

  /// Push a command onto the per-frame queue. UI thread only.
  void applyMutation(EditorCommand command) { queue_.push(std::move(command)); }

  /**
   * Apply an incremental source edit directly to the current document.
   *
   * Unlike \ref EditorCommand::Kind::ReplaceDocument, this preserves document identity and routes
   * the edit through \ref svg::source::SourceView.
   *
   * @param edit Source edit request.
   */
  xml::ApplySourceEditResult applySourceEdit(const svg::source::SourceEdit& edit);

  /// Read the drafts of the source pane again, with the whole text if needed, and publish what is
  /// still wrong. The pane text does not change.
  /// @return True if the document took one of them.
  bool retryDrafts();

  /// Publish the diagnostic of the broken text again after commands moved it, unless a command
  /// published something else.
  ///
  /// @param before Diagnostic of the broken text before the commands.
  void publishMovedDiagnostic(const std::optional<ParseDiagnostic>& before);

  /// Publish the diagnostic of the document's own source in place of the last one, which is about
  /// an edit that was refused and that the user has taken back.
  void discardRefusedEditDiagnostic();

  /// Direct access to the command queue. Tools push via `applyMutation`;
  /// this accessor exists for tests and for the main loop's `flushFrame`.
  [[nodiscard]] CommandQueue& queue() { return queue_; }

  /// Whether any document mutations are queued for the next frame flush.
  [[nodiscard]] bool hasPendingMutations() const { return !queue_.empty(); }

  /// Drain and apply any pending commands. Called once per frame at the
  /// start of the main loop. Returns true if any commands were applied
  /// (so the caller can decide whether to re-render).
  ///
  /// Bumps the frame version when commands are applied OR when the document
  /// itself was replaced via `setDocument` since the last flush.
  ///
  /// @param onSplit Called at each split of the queue with its position, when the commands in front
  /// of it are applied and those behind it are not. `lastFlushResult()` has the changes until then.
  bool flushFrame(const std::function<void(std::uint64_t position)>& onSplit = {});

  /// Metadata from the most recent `flushFrame()` call.
  [[nodiscard]] const FlushResult& lastFlushResult() const { return lastFlushResult_; }

  /// True while flushed source deltas wait for the source pane to mirror them.
  [[nodiscard]] bool hasUnmirroredSourceDeltas() const {
    return unmirroredSourceDeltasOverflowed_ || !unmirroredSourceDeltas_.empty();
  }

  /**
   * Take the source deltas flushed since the previous call, in application order. Each entry has
   * all deltas of one command. A command that moves an element has one that removes it and one that
   * inserts it, and the pane must take both or none.
   *
   * Every `flushFrame()` resets `lastFlushResult()`, including a no-op flush, so a tool that
   * flushes its own edit and is followed by any other flush would otherwise lose the deltas before
   * the source pane mirrors them. These accumulate until taken. Replacing the document discards
   * them, because they describe source that no longer exists.
   *
   * Hosts without a source pane never take them, so at most `kMaxUnmirroredSourceDeltas` with
   * `kMaxUnmirroredSourceDeltaBytes` of text are kept. Past that the list is dropped and this
   * returns `std::nullopt` once: the caller must compare its text with the whole source instead.
   */
  [[nodiscard]] std::optional<std::vector<SourceDeltasOfCommand>> takeUnmirroredSourceDeltas() {
    std::vector<SourceDeltasOfCommand> deltas = std::exchange(unmirroredSourceDeltas_, {});
    unmirroredSourceDeltaCount_ = 0;
    unmirroredSourceDeltaBytes_ = 0;
    if (std::exchange(unmirroredSourceDeltasOverflowed_, false)) {
      return std::nullopt;
    }
    return deltas;
  }

  /// Most flushed source deltas kept for `takeUnmirroredSourceDeltas()` before they are dropped.
  static constexpr std::size_t kMaxUnmirroredSourceDeltas = 4096;
  /// Most bytes of old and new text in these deltas.
  static constexpr std::size_t kMaxUnmirroredSourceDeltaBytes = 16u * 1024u * 1024u;

  /// Advances on every change that can alter a clip guide without changing the selected
  /// element's transform. Unlike lastFlushResult(), survives no-op frame flushes.
  [[nodiscard]] std::uint64_t nonTransformRevision() const { return nonTransformRevision_; }

  /// Generation counter bumped only when `setDocument` replaces the inner
  /// SVGDocument, as when a file is opened. An edit never does. The
  /// inner document's storage address is stable across a replacement (the
  /// optional lives inside this object), so pointer-identity is NOT a
  /// reliable "is this the same document" check - consumers that cache
  /// per-document state (like the compositor's `activeHints_` backing an
  /// entity space) need this counter to know when to tear that state down.
  ///
  /// Distinct from `frameVersion_`: the frame counter bumps on every
  /// mutation (including every drag frame's `SetTransformCommand`), which
  /// would be catastrophic to treat as a document replacement.
  [[nodiscard]] std::uint64_t documentGeneration() const {
    return documentGeneration_.load(std::memory_order_acquire);
  }

  /// Monotonic frame version counter. Bumped on every state change visible
  /// to the renderer (mutation flush or document replacement). The render
  /// thread polls this to detect updates without locking the document.
  [[nodiscard]] std::uint64_t currentFrameVersion() const {
    return frameVersion_.load(std::memory_order_acquire);
  }

  /// Adopt font resolutions while the renderer and preview worker are idle. The frame version
  /// advances, but document generation, authored source, and undo history do not change.
  bool refreshFontResources();

  /**
   * Advance playback without changing source, document identity, or the command queue.
   * Returns false when document access is busy or the time is unchanged.
   * @param seconds Finite document time in seconds.
   */
  bool setAnimationTime(double seconds);

  /**
   * Set the URL of the document's file, which decides whether a reference with a file name names an
   * element of this document. It also applies to every later parse of the document. The source and
   * the undo history do not change.
   *
   * @param url URL, or empty for a document without a file.
   * @return True if the URL of the open document changed, so its rendering can differ. If document
   *   access is busy, \ref applyPendingDocumentUrl changes it later.
   */
  bool setDocumentUrl(std::string_view url);

  /// Finish a \ref setDocumentUrl that found document access busy. Returns true if the URL of the
  /// open document changed.
  bool applyPendingDocumentUrl();

  /// URL that parses of the document use, or empty. Set by \ref setDocumentUrl.
  RcString documentUrl() const { return documentUrl_; }

  /// Start a fresh animation session without source edits; retry when document access is busy.
  bool restartAnimations();

  /// Non-blocking snapshot of the document's animation clock and next frame boundary.
  struct AnimationFrameSchedule {
    /// True when document access succeeded without blocking.
    bool available = false;
    /// Current document time in seconds when `available` is true.
    double currentTime = 0.0;
    /// Next change time from `AnimationSystem::nextAnimationFrameTime()`.
    std::optional<double> nextFrameTime;
  };

  struct PreviewRange {
    double duration = 0;  ///< Finite timeline or common loop length in seconds, zero if unknown.
    bool loops = false;
  };

  /// Resolve the transport range without waiting for the render thread.
  [[nodiscard]] std::optional<PreviewRange> previewRange();

  /// Query the next animation boundary without blocking on a busy render worker.
  [[nodiscard]] AnimationFrameSchedule nextAnimationFrameSchedule();

  /// Deliver a preview mouse event without an authored edit. Busy access is retried by the caller.
  /// @param type Mouse event to deliver. @param target Hit element in the current document.
  /// @return True when an animation interval changed.
  bool dispatchMouseEvent(svg::EventType type, const svg::SVGElement& target,
                          std::span<const svg::SVGElement> instancePath = {});

  /// Frame-boundary font adoption identity, distinct from the manager's individual face counter.
  [[nodiscard]] std::uint64_t fontResourceRevision() const { return fontResourceRevision_; }

  /// Test hook: re-parse @p svgBytes into a fresh document via `SVGParser`. On failure the
  /// existing document is left intact and `lastParseError()` returns the parser's diagnostic, so
  /// the caller can surface a line and reason in a text editor.
  /// @param svgBytes SVG source bytes to parse.
  /// @return True when the source parsed and replaced the document.
  [[nodiscard]] bool loadFromString(std::string_view svgBytes);

  /// Load a document from the text of a source pane that can have drafts, and keep the drafts as
  /// drafts. The file keeps the encoding of the current document.
  ///
  /// @param paneText Text of the source pane.
  /// @param editsToSourceText What \ref editsToSourceText returned for \p paneText.
  /// @return Why the text cannot be loaded, or `std::nullopt`. After an error nothing has changed,
  ///   and \ref parseDiagnostics does not have the error.
  [[nodiscard]] std::optional<ParseDiagnostic> loadPaneText(
      std::string_view paneText, std::span<const svg::source::SourceEdit> editsToSourceText);

  /// Encode source text of this document as the bytes of a file, in the encoding of the file that
  /// the document was loaded from. Does not wait for access to the document.
  /// @param sourceText Source text in UTF-8.
  /// @return The bytes, or an error if a file with this text could not be read again.
  [[nodiscard]] ParseResult<std::string> encodeSource(std::string_view sourceText) const;

  /// The diagnostic from the most recent failed `loadFromString` /
  /// `ReplaceDocumentCommand`. Cleared on every successful parse - so
  /// `has_value()` is the live "is the source pane currently invalid?"
  /// signal.
  [[nodiscard]] const std::optional<ParseDiagnostic>& lastParseError() const {
    return lastParseError_;
  }

  /// All warnings and the fatal error, if any, published by the most recent parse operation.
  [[nodiscard]] const std::vector<ParseDiagnostic>& parseDiagnostics() const {
    return parseDiagnostics_;
  }

  /// Monotonic revision for \ref parseDiagnostics.
  [[nodiscard]] std::uint64_t parseDiagnosticsRevision() const { return parseDiagnosticsRevision_; }

private:
  std::uint64_t fontResourceRevision_ = 0;
  /// Apply one coalesced command. SetTransform changes only the transient layout transform;
  /// ReplaceDocument parses the bytes into a new document that replaces \ref sourceView_.
  void applyOne(const EditorCommand& command);

  /// Apply a text-outline selection as one all-or-nothing source/DOM edit.
  void applyReplacementBatch(const EditorCommand& command);

  /// Insert newly authored text and mirror its initial content into source.
  void applyInsertText(const EditorCommand& command);

  /// Paste clipboard shapes into the document DOM and collect emitted source deltas.
  void applyPasteShapes(const EditorCommand& command);

  /// Replace the entire document from serialized SVG bytes.
  void applyReplaceDocument(const EditorCommand& command);

  /// Apply SetTransform, SetAttribute, RemoveAttribute, InsertElement, or DeleteElement.
  void applyElementMutation(const EditorCommand& command);

  /// Apply SetTextContent via source-preserving span edits when provided, else full text replace.
  void applySetTextContent(const EditorCommand& command);

  /// Apply the commands of a flush in order, and call \p onSplit between them.
  void applyQueuedCommands(CommandQueue::FlushResult& flush,
                           const std::function<void(std::uint64_t position)>& onSplit);

  /// Apply an admitted queued command; return true if rollback invalidated later handles.
  bool applyQueuedCommand(EditorCommand& command);

  /// Count a leading contiguous run of DeleteElement commands eligible for batched removal.
  [[nodiscard]] std::size_t countContiguousDeleteBatch(
      std::span<const EditorCommand> remaining) const;

  /// Apply a contiguous run of DeleteElement commands in one batched source-store pass.
  void applyDeleteBatch(std::span<EditorCommand> run);

  /// Accumulate flush metadata only after deferred admission accepts the command.
  void recordAppliedCommand(const EditorCommand& command);

  void publishParseDiagnostics(std::vector<ParseDiagnostic> warnings,
                               std::optional<ParseDiagnostic> fatalError);

  /// Drain pending byte deltas from `sourceView_` into `lastFlushResult_.sourceDeltas`.
  void drainSourceViewDeltas(bool recordUndoChanges = true);
  void applySettleTransform(const EditorCommand& command);
  void applyUndoStep(const EditorCommand& command);

  /// Open the bytes of a file as the open document, with its URL. Every parse of the document goes
  /// through this function.
  ParseResult<svg::source::SourceView> openBytes(std::string_view svgBytes,
                                                 ParseWarningSink& sink) const;

  /// Open \p sourceText, which may have the encoding declaration of the file it was decoded from.
  ParseResult<svg::source::SourceView> openSourceText(std::string_view sourceText,
                                                      ParseWarningSink& sink) const;

  /// Parse the text of \ref sourceView_ as a document that runs its scripts.
  /// @pre \ref sourceView_ has a value.
  ParseResult<svg::SVGDocument> parsePreviewCopy(ParseWarningSink& sink) const;

  /// Update \ref previewScriptError with those of \p diagnostics that are about scripts.
  void notePreviewScriptErrors(std::span<const ParseDiagnostic> diagnostics);

  /// A copy of the document that runs its scripts.
  struct ScriptPreview {
    svg::SVGDocument document;
    svg::DonnerController controller;
  };

  /// Record that the canvas shows another document.
  void documentReplaced();

  std::optional<svg::source::SourceView> sourceView_;
  std::optional<ScriptPreview> preview_;
  std::optional<ParseDiagnostic> previewScriptError_;
  script::ScriptLimits previewScriptLimits_;
  RcString documentUrl_;             //!< URL of the open document, or empty.
  bool documentUrlPending_ = false;  //!< \ref sourceView_ does not have \ref documentUrl_ yet.
  CommandQueue queue_;
  std::atomic<std::uint64_t> frameVersion_{0};
  std::atomic<std::uint64_t> documentGeneration_{0};
  std::uint64_t nonTransformRevision_ = 0;

  std::optional<ParseDiagnostic> lastParseError_;
  std::vector<ParseDiagnostic> parseDiagnostics_;
  std::uint64_t parseDiagnosticsRevision_ = 0;
  /// Add the deltas of one command to `lastFlushResult_`, and keep them for
  /// `takeUnmirroredSourceDeltas()`, or mark that list overflowed.
  void addSourceDeltasOfCommand(SourceDeltasOfCommand sourceDeltas);

  FlushResult lastFlushResult_;
  /// Flushed source deltas not yet taken by `takeUnmirroredSourceDeltas()`, one entry per command.
  std::vector<SourceDeltasOfCommand> unmirroredSourceDeltas_;
  /// Number of deltas in all entries of `unmirroredSourceDeltas_`.
  std::size_t unmirroredSourceDeltaCount_ = 0;
  /// Bytes of text in `unmirroredSourceDeltas_`.
  std::size_t unmirroredSourceDeltaBytes_ = 0;
  /// Set when more deltas accumulated than are kept and the list was dropped.
  bool unmirroredSourceDeltasOverflowed_ = false;
  /// True after a refused edit hit a limit until cleared or replaced.
  bool lastEditExceededLimit_ = false;
  /// Typed failure classification from the most recent `applySourceEdit` call.
  svg::source::SourceEditFailureReason lastSourceEditFailureReason_ =
      svg::source::SourceEditFailureReason::None;
  /// True when the most recent `applySourceEdit` call kept the edit as a draft.
  bool lastSourceEditKeptAsDraft_ = false;
};

}  // namespace donner::editor
