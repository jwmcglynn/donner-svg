# Structured Source Editing {#StructuredSourceEditing}

\tableofcontents

## Overview

The editor keeps the SVG source pane and the canvas as two views of one document,
edited in both directions through `donner::svg::source::SourceView` (`//donner/svg/source`):

- **Source to canvas.** Typing in the source pane applies byte-range edits
  (`SourceView::applyEdit`) to the live document. A bounded sibling run around the
  changed region is reparsed into the live DOM while preserving untouched element
  identities. If the edited text is temporarily malformed, the unaccepted edit is
  held as a draft (`SourceDraftList`) while the rest of the document remains
  interactive on the canvas; once the syntax is repaired, pending drafts are
  retried and applied.
- **Canvas to source.** Canvas and DOM operations (drag transforms, element
  insertion/removal, attribute and style edits, and raw `xml::XMLNode` mutations)
  mutate the tree directly through `TreeChange` / `TreeObserver`. `SourceView`
  observes committed tree mutations, updates only the affected byte spans and
  ancestor lengths, and emits `SourceByteDelta` records mirrored back into the
  source pane in place without regenerating surrounding formatting.
- **Structural source moves.** Dragging an element's source-gutter handle over
  another element previews the insertion point on the source and canvas. A valid
  drop queues one DOM reparent/reorder operation; `SourceView` mirrors the
  committed order back into the source pane without text-surgery cut-and-paste.
- **Unified chronological undo and redo.** Canvas gestures and source-pane edits
  record byte-delta `UndoStep` entries onto a single `UndoTimeline`. Undo and
  redo work in exact reverse/forward chronological order regardless of whether
  focus is in the canvas or the source pane.

Guarantees callers can rely on:

- **One document model.** `SVGDocument` holds only the live DOM and attributes
  (no retained source buffer or anchor table in embedded builds). `SourceView`
  wraps an `SVGDocument` when an editor or tool needs live source projection, and
  `//donner/svg:svg_excludes_source_view_audit_test` enforces that `//donner/svg`
  never depends on `//donner/svg/source`.
- **Length-based source ranges.** Every attached XML node stores its opening-tag,
  closing-tag, and total byte lengths (`SourceNodeLengths`), so byte ranges are
  computed by summing preceding siblings and ancestor opening tags without a
  global anchor table.
- **Style and prolog synchronization.** Edits to `<style>` content shift
  stylesheet source maps in place, and prolog `<?xml-stylesheet?>` edits update
  the document's attached external stylesheets.
- **No echo loops.** Mirroring a DOM-originated delta back into the source pane
  uses source-change suppression so it does not re-trigger a source-to-canvas
  reparse.
- **Monotonic versioning.** `SourceView::sourceVersion()` advances on every
  accepted canvas or source edit.
- **Draft safety on save.** Unaccepted malformed drafts remain visible in
  `SourceView::paneText()` and can be saved verbatim with a non-fatal warning;
  edits that exceed a resource limit set `SourceView::hasLimitError()` and block
  saving until resolved.
- **Revision-bound structural gestures.** A source move records document
  generation, frame version, and source hash. Any intervening source or DOM edit
  rejects the drop instead of applying it to stale elements or offsets.

## Architecture Snapshot

**Source view (`donner/svg/source`).**

- `SourceView` (`donner/svg/source/SourceView.h`) owns an `SVGDocument`, the
  accepted document text (`sourceText()`), pending unaccepted drafts
  (`SourceDraftList`), and the `TreeObserver` that reflects DOM changes into
  bytes.
- `SourceView::Open(text, warningSink, options)` parses an SVG string and
  attaches a `SourceView` preserving exact bytes, prolog/epilog pieces, comments,
  processing instructions, and doctype. `SourceView::Attach(document, options)`
  serializes an existing `SVGDocument` via `WriteSvg` and attaches a `SourceView`
  while keeping every existing live element handle intact.
- `SourceView::applyEdit(SourceEdit)` applies a pane-space byte edit, returning
  a `SourceEditResult` (`accepted`, `keptAsDraft`, `limitExceeded`, `refused`,
  `diagnostic`, `sourceVersion`).
- `SourceView::takePendingByteDeltas()` drains `SourceByteDelta` records
  (`start`, `oldLength`, `oldText`, `newText`) emitted by accepted DOM or source
  mutations.

**Editor sync and unified undo (`donner/editor`).**

- `AsyncSVGDocument` always owns a `SourceView` when a document is loaded and
  drains `SourceView` byte deltas during `flushFrame()`.
- `DocumentSyncController` owns source-pane typing debounce, parse-error markers,
  source-origin `UndoStep` recording, and mirroring `SourceView` deltas (or full
  pane text after undo/redo) back into `TextEditor`.
- `UndoTimeline` stores chronological byte-delta `UndoStep` entries
  (`UndoOrigin::Canvas` and `UndoOrigin::Source`) with selection opening-tag
  offsets and source cursor positions. `EditorShell` installs an
  `ExternalHistoryHandler` on `TextEditor` so `Cmd/Ctrl+Z` and
  `Cmd/Ctrl+Shift+Z` always route through `EditorApp`'s single timeline
  regardless of pane focus.
- `SourceStructuralMove` (`donner/editor/SourceStructuralMove.h`) validates and
  commits DOM-first structural moves initiated from the source gutter.

## API Surface

`SourceView` (`donner/svg/source/SourceView.h`):

```cpp
static ParseResult<SourceView> Open(std::string_view text, ParseWarningSink& warningSink,
                                    const Options& options = {},
                                    SVGDocument::Settings settings = {});
static Expected<SourceView, DomError> Attach(SVGDocument document, const Options& options = {});

std::string_view sourceText() const;
std::string paneText() const;
std::uint64_t sourceVersion() const;
bool hasDrafts() const;
bool hasLimitError() const;

SourceEditResult applyEdit(const SourceEdit& edit);
SourceEditResult applyAcceptedDocumentEdit(std::size_t docStart, std::size_t docEnd,
                                           std::string_view replacement);
std::size_t retryDrafts();
void clearLimitDrafts();

std::optional<SourceRange> nodeRange(const SVGElement& element) const;
std::optional<SourceRange> openingTagRange(const SVGElement& element) const;
std::optional<SourceRange> closingTagRange(const SVGElement& element) const;
std::optional<SourceRange> valueRange(const SVGElement& element) const;
std::optional<SourceRange> attributeRange(const SVGElement& element,
                                          const xml::XMLQualifiedNameRef& name) const;
std::optional<SourceByteDelta> planAttributeChange(const SVGElement& element,
                                                   const xml::XMLQualifiedNameRef& name,
                                                   std::optional<std::string_view> newValue) const;
std::vector<SourceByteDelta> takePendingByteDeltas();
```

`DocumentSyncController` (`donner/editor/DocumentSyncController.h`): constructed
with the initial source; `resetForLoadedDocument`, `handleTextEdits`,
`flushPendingTextEdits`, `mirrorSourceDeltas`, `syncParseErrorMarkers`,
`applyPendingWritebacks`, `nextTextSyncWakeSeconds`.

`EditorApp`: `structuredEditingEnabled()` / `setStructuredEditingEnabled(bool)`
(default `true`); `undo()` / `redo()` / `applyHistoryAction(...)`;
`moveElementBefore(...)` validates and queues cross-parent or same-parent DOM
moves used by source dragging.

## Testing and Observability

- **`//donner/svg/source/tests:source_view_tests`**,
  **`//donner/svg/source/tests:source_to_canvas_tests`**, and
  **`//donner/svg/source/tests:source_view_failure_tests`** cover
  `SourceView::Open` / `Attach`, canvas-to-source reflection, bounded
  source-to-canvas reparsing, draft tracking and retry, limit refusal, and
  length-sum invariants.
- **`//donner/svg:svg_excludes_source_view_audit_test`** and
  **`//tools/ci:native_shipped_symbol_absence_test`** verify that embedded
  non-editor products never depend on or link `//donner/svg/source` or
  source-editing code.
- **`//donner/editor/tests:undo_parity_tests`** and
  **`//donner/editor/tests:undo_timeline_tests`** cover unified chronological
  canvas + source undo/redo regardless of focus, broken draft undo/redo, Emacs
  non-destructive undo chains, and throttled typing flushes.
- **`//donner/editor/tests:document_sync_controller_tests`** covers bidirectional
  sync: source-pane debounce, delta mirroring with suppression, fallback
  mirroring, parse-error markers, and transform writebacks.
- **`//donner/editor/tests:structured_editing_stress_tests`** exercises the editor
  sync path under the deterministic replay/stress harness (see
  [Deterministic Replay Testing](deterministic_replay_testing.md)).
- **`//donner/editor/tests:source_structural_move_tests`** covers DOM-first source
  moves, cross-parent ordering, lock/cycle/root/no-op rejection, source with a
  final newline, and stale-plan rejection.
- **`//donner/editor/tests:text_editor_tests`** covers source-gutter drag event
  routing, non-mutating preview decoration, and cancellation cleanup.
- **`//donner/svg/tests:document_parity_tests`** and
  **`//donner/svg/tests:document_parity_fuzzer`** test sequences of DOM and
  source edits against a fresh parse to verify DOM and rendered parity.

## Limitations and Future Extensions

- When a source edit cannot be reparsed within a bounded local run (for example,
  doctype internal subset and custom entity declaration edits), `SourceView`
  falls back to reparsing the document under the same resource budgets.
- Structural source dragging currently moves one complete element before
  another source-backed element. Arbitrary text drag/drop and cross-document
  moves are not supported.
