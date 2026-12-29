# Design: Drag-end latency elimination

**Status:** Implemented. The end of a drag does not read the document again.
**Author:** Claude Opus 4.7
**Created:** 2026-04-18

## Summary

At the end of a drag the canvas must stay as fast as during the drag. The compositor keeps bitmaps
for layers and segments, keyed by the elements of the document. If the document were replaced at the
end of a drag, all of these bitmaps would have to be drawn again.

This is why the end of a drag only writes text:

- Each step of a drag changes the `transform` of the live element.
- `svg::source::SourceView` follows the change and changes the affected bytes of the source text. It
  finds them from the lengths of the nodes, so no later position has to be updated.
- `DocumentSyncController::applyPendingWritebacks` copies the changed bytes to the source pane. It
  does not send them back to the document.

The document and its elements stay the same, so the compositor keeps its bitmaps. The same holds for
an edit in the source pane.

## Testing and Validation

- `//donner/editor/tests:render_worker_e2e_tests`: `DragEndWritebackKeepsTheCompositorLayers`,
  `WritebackDoesNotResizeCanvasAndRerasterFilterLayers` and `SourcePaneEditAvoidsReset` check that the
  compositor is not reset and that layers of other elements are not drawn again.
- `//donner/editor/tests:rnr_replay_tests`: `FilterSnapbackReproPreservesCompositorAcrossWriteback`
  replays a recorded drag and checks that the compositor is built once.
- `//donner/editor/tests:source_pane_keeps_document_tests` checks that edits in the source pane keep
  the document.

## Further reading

- [0078: One Document Model for DOM and Source Editing](0078-document_editing_model.md)
- [Structured Source Editing](../structured_source_editing.md)
- [0035: Filter Layer Compose-Offset Bug](0035-filter_layer_compose_offset_bug.md)
- The original plan: `git show db3178c8071e6fcf3c48696fd19247ce8614ac86:docs/design_docs/0026-2-drag_end_latency.md`
