# Design: Direct-First Editor Composited Rendering

**Status:** Draft (implementation complete; current-policy benchmark measurements pending; PR validation in progress)
**Author:** Donner Contributors
**Model:** Not recorded
**Created:** 2026-12-30

## Summary

The editor defaults to `CompositedRenderingMode::Auto`, backed by `PromotionPolicy::DirectFirst` in
`CompositorController`. Simple, medium, and filter-free vector scenes that fit inside the 120 Hz
direct-frame estimate render straight to the main renderer target with zero retained tile or layer
allocations, skipping the eager full-canvas static-segment warmup and double-render path used when
an explicit compositor mode has zero promoted layers. Scenes with SVG `<filter>` subtrees, external
`<use>`, or estimated direct draw costs exceeding `DirectFirstFrameBudgetMs()` (4.5 ms) enter
selective compositing, caching expensive filter subtrees and heavy static backgrounds behind active
drag targets while keeping cheap non-filtered spans immediate and enforcing explicit working-set
memory eviction bounds.

This design extends [0025-composited_rendering](0025-composited_rendering.md) without changing
renderer pixel semantics or introducing any CPU readbacks, snapshots, or re-uploads in ordinary
rendering, composition, or presentation. It also cleans up the editor View-menu selector to expose
`Auto` (default), `Direct`, `Filters Only`, and `All`.

Tracking issue: #4010. Related issues: #1718 (renderer GPU working-set accounting), #2874 (bounds
for text, markers, images, and external `<use>` promotion), #1666 and #1712 (browser interaction
latency gates and tail latency).

## Goals

- Keep `CompositedRenderingMode::Auto` as the default editor mode, rendering simple, medium, and
  cheap vector scenes directly with zero per-layer backing textures or static segment surfaces when
  estimated frame cost stays inside the 4.5 ms direct-first budget (headroom inside 8.33 ms / 120 Hz).
- Preserve explicit override and diagnostic modes in the View menu and `RenderWorker`:
  `Auto` (default), `Direct`, `FilterOnly`, and `All`.
- Selectively promote and cache when caching pays off: SVG `<filter>` subtrees, heavy static
  backgrounds behind actively dragged targets, and complex subtrees whose redraw cost exceeds
  backing-texture overhead within the working-set memory budget.
- Calibrate backend cost estimates from `supportsTextureSnapshotCompositing()`, strictly decoupled
  from `requiresTextureSnapshotPresentation()`.
- Track compositor working-set memory (`peakRetainedMemoryBytes()`, `totalEvictionCount()`, and
  per-frame `RenderFrameStats` fields) and evict low-priority retained tiles when retained bytes
  exceed `workingSetMemoryBudgetBytes()`.
- Introduce zero new CPU readbacks, snapshots, or re-uploads in ordinary rendering, composition,
  or presentation.
- Record real before/after benchmarks (p50/p95/p99 frame times vs 8.33 ms and working-set bytes)
  on TinySkia and Geode across simple, medium, heavy-vector, heavy-filter, and splash scenes.

## Non-Goals

- Changing renderer-level GPU buffer/texture pool accounting tracked in #1718.
- Implementing new bounds for text, markers, images, or external `<use>` promotion tracked in
  #2874.
- Adding any GPU-to-CPU readback, CPU bitmap upload, or presentation fallback.
- Altering SVG paint, filter, blend, mask, or anti-aliasing semantics.
- Introducing wall-clock-flapping promotion heuristics; mode and span classification are
  deterministic functions of scene geometry, backend capability, and memory budget.

## Next Steps

- Run `//donner/svg/compositor/benchmarks:compositor_mode_bench` for the current `auto`
  configuration (`preserveCompleteTileSet = true`), `auto-payloadless`, `direct`, `filter-only`,
  and `all` after `GeodeDevice::waitForQueueIdle()` synchronization on both headless `llvmpipe` /
  TinySkia and native hardware GPUs (Metal/Vulkan).
- Investigate cross-mode pixel hash differences on `splash` and TinySkia `medium` / `heavy_filter`
  (tracked separately from `DirectFirst` policy gating).
- Finish CI review and PR validation for #4010.

## Implementation Plan

- [x] Milestone 1: Baseline measurement
  - [x] Add `//donner/svg/compositor/benchmarks:compositor_mode_bench` covering TinySkia and Geode
        across `simple`, `medium`, `heavy_vector`, `heavy_filter`, and `splash` scenes at
        1280x720, 3840x2160, and 5120x2880 for `idle`, `drag`, `pan`, `zoom`, and `anim`.
  - [ ] Capture current-policy measurements for `direct`, `filter-only`, `all`, `auto`, and
        `auto-payloadless`.
- [x] Milestone 2: Direct-first `Auto` policy and memory bounds
  - [x] Add `PromotionPolicy::{Explicit, DirectFirst}` and `workingSetMemoryBudgetBytes` to
        `CompositorConfig`, plus deterministic `EstimateSceneDirectCost` /
        `EstimateSceneDirectFrameMs` / `ShouldUseDirectFirstMode` calibrated via
        `supportsTextureSnapshotCompositing()`.
  - [x] Skip eager full-canvas static-segment warmup in `renderWithoutPromotedLayers` under
        `DirectFirst` when `layers_.empty()`, and avoid duplicate `prepareDocumentForRendering`
        calls when transitioning out of direct mode.
  - [x] Tune `EstimateStaticSpanPresentationCost` for `DirectFirst` (`drawOpWeight` 20/40,
        `verbWeight` 2.5/5.0, `kRetainedByteCost = 1/64`) so plain vector spans stay immediate
        while genuinely heavy vector backgrounds behind active drags cache cleanly.
  - [x] Add `peakRetainedMemoryBytes()`, `totalEvictionCount()`, and 3-pass
        `evictForWorkingSetBudget` (complexity-bucket layers, then filter-free layers, then largest
        immediate-safe static segments), preserving GPU residency via `budgetImmediate = true`.
- [x] Milestone 3: Editor mode selector cleanup
  - [x] Update `CompositedRenderingMode` to `{Auto, Direct, FilterOnly, All}` with `Auto` default
        across `EditorMenuModel`, `MenuBarPresenter`, `EditorShell`, `RenderWorker`, and tests.
- [ ] Milestone 4: Verification and publication
  - [x] Add unit tests in `//donner/svg/compositor:compositor_tests` covering direct-first bypass,
        filter-triggered transition, working-set eviction bounds, payloadless immediate span
        composition safety, and zero readbacks on texture-snapshot composition.
  - [ ] Record current-policy before/after benchmark tables below.
  - [ ] Finish full affected test suite, Geode editor integration lane, lint, format, and CMake
        checks, and independent review.

## Architecture

```mermaid
flowchart TD
  Doc["SVGDocument + RenderingInstanceComponent"] --> Eval["EstimateSceneDirectCost"]
  Cap["supportsTextureSnapshotCompositing()"] --> Eval
  Mem["workingSetMemoryBudgetBytes()"] --> Evict["evictForWorkingSetBudget"]
  Eval --> Mode{"ShouldUseDirectFirstMode"}
  Mode -->|"Backdrop filter, or no filter & est. <= 4.5 ms"| Direct["Direct full-frame draw (0 tile allocations)"]
  Mode -->|"Filter, external <use>, or est. > 4.5 ms"| Promote["Selective layer promotion + static segments"]
  Promote --> Mem
  Evict -->|"Bucket layers, non-filter layers, largest safe spans"| Direct
  Direct --> Present["Main renderer frame (composedFrameStandsInForTiles)"]
  Promote --> Compose["GPU-resident / CPU compose pass"]
  Compose --> Present
```

### Mode Matrix

| `CompositedRenderingMode` | View Menu Label | Default | Behavior |
| --- | --- | --- | --- |
| `Auto` | `Auto` | Yes | `PromotionPolicy::DirectFirst`, `MandatoryHintScope::FilterOnly`, `autoPromoteAnimations = false`, `complexityBucketing = true` (`minCostToBucket = 48`). Renders cheap/non-filtered scenes directly with zero tile memory; selectively promotes filters and heavy scenes within the working-set budget. Nothing below an element with a blend mode gets a layer. |
| `Direct` | `Direct` | No | No `CompositorController`; every frame renders directly through `RendererDriver::drawInterruptibly`. |
| `FilterOnly` | `Filters Only` | No | Legacy `Explicit` policy: caches `<filter>` layers only, and none below an element with a blend mode; animation promotion and complexity bucketing disabled. |
| `All` | `All` | No | Legacy `Explicit` policy: `MandatoryHintScope::All`, animation promotion, and complexity bucketing (`minCostToBucket = 5`). |

### Cost and Memory Policy

All decisions use deterministic scene geometry, effect flags, canvas size, and
`supportsTextureSnapshotCompositing()` (never wall-clock timing and never
`requiresTextureSnapshotPresentation()`):

- **Scene-level direct-first gate:** `ShouldUseDirectFirstMode` selects direct rendering when the
  document reads a filter backdrop (which cannot be split cleanly), or when it has zero `<filter>`
  elements, no external `<use>`, and `EstimateSceneDirectFrameMs <= 4.5 ms`. When `activeHints_` is
  non-empty (explicit selection, drag, or resize via `promoteEntity`), `shouldUseDirectMode`
  returns `false` so promoted interaction layers preserve 120 Hz lockstep UI-thread drag
  presentation, then returns to direct mode once demotion hysteresis clears.
- **No empty-layer warmup allocation:** When `DirectFirst` leaves `layers_.empty()`,
  `renderWithoutPromotedLayers` does not call `warmFirstFrameCaches`, eliminating both the
  full-canvas offscreen allocation (3.52 MiB at 720p, 31.64 MiB at 4K, 56.25 MiB at 5K) and the
  second full-scene render per frame. When `warmFirstFrameCaches` does run (for selective layers),
  it records the high-water mark and enforces `evictForWorkingSetBudget` before finishing frame 1.
- **Static span cost weighting:** Under `DirectFirst`, `EstimateStaticSpanPresentationCost` sets
  `drawOpWeight = textureCompositing ? 20.0 : 40.0`, `verbWeight = textureCompositing ? 2.5 : 5.0`,
  `areaWeight = usesAreaCostlyPaint ? (textureCompositing ? 0.01 : 0.08) : 0.0`, fixed overhead
  `1024`, and `kRetainedByteCost = 1.0 / 64.0`. Payloadless immediate static spans apply only when
  `activeHints_.empty()` and `!estimatedUsesAreaCostlyPaint`, keeping solid vector backgrounds
  (including the 120-rect background in `heavy_filter`) immediate at rest while keeping active
  drag splits complete and gradient-heavy filtered scenes consistent across selection clicks.
  Genuinely heavy vector backgrounds (2,000 paths in `heavy_vector` at 720p) cache during active
  drags. Inside `RenderWorker`, `Auto` sets `preserveCompleteTileSet = true` so scenes with
  mandatory `<filter>` layers retain complete tile sets for tile reuse rather than collapsing to
  `full-canvas`, and provably empty/off-canvas direct-mode frames report `completeWithoutTiles`
  via geometric bounds. Filter-free scenes still run in zero-byte direct mode.
- **Working-set accounting and eviction:** `EffectiveCompositorWorkingSetBudget` caps retained
  compositor bytes at `min(EffectiveCompositorMemoryBudget() / 2, 128 MiB)` on native builds and
  `min(EffectiveCompositorHeapBitmapBudget(), 64 MiB)` on Emscripten. When `totalBitmapMemory()`
  exceeds the cap while no element is promoted for an interaction, or reaches a hard limit
  (`retainedMemoryBudgetBytes()`, `heapBitmapBudgetBytes()`) during one, `evictForWorkingSetBudget`
  releases payloads and marks slots `budgetImmediate = true` in three passes:
  complexity-bucket-only layers, filter-free non-active layers, and largest immediate-safe static
  segments.
- **Presentation safety:** `canSkipMainCompose` refuses to skip main-target composition whenever
  `hasPayloadlessImmediateSlot()` is true, and `composedFrameStandsInForTiles()` accepts
  direct-mode frames and payloadless immediate-span frames under `DirectFirst` so `RenderWorker`
  presents the GPU-resident main frame (still blocked when `withholdCompositorTilesForTesting_`
  withholds tiles).

## Security / Privacy

- Untrusted SVG documents cannot force unbounded compositor surface allocation: direct-first skips
  backing surfaces on simple/medium documents, `evictForWorkingSetBudget` provides a soft cap
  (evicting complexity-bucket layers, filter-free non-active layers, and immediate-safe static
  segments while keeping filtered and active-interaction layers intact), and
  `RendererSurfaceBudget` enforces the hard allocation cap on large canvases and complex documents.
- Zero new GPU-to-CPU readbacks, snapshots, or re-uploads occur during ordinary rendering,
  composition, or presentation. Enforced by `//donner/svg/compositor:compositor_tests`
  (`DirectFirstHandlesTextureCompositionWithoutReadbackFallback` and
  `DirectFirstUsesZeroReadbacksOnFilteredTextureComposition`) and `tools/lint.sh`.

## Testing and Validation

- `//donner/svg/compositor:compositor_tests` enforces:
  - Simple/non-filtered scenes stay direct with zero offscreen allocations and zero tile bytes
    (`DirectFirstKeepsSimpleVectorSceneDirectWithZeroTileMemory`).
  - Adding/removing `<filter>` transitions cleanly between direct mode and selective compositing
    (`DirectFirstTransitionsToSelectiveCompositingWhenFilterAdded`).
  - Exceeding `workingSetMemoryBudgetBytes` evicts low-priority payloads, retains the mandatory
    filtered layer, and increments eviction counters
    (`DirectFirstEvictsLowPriorityTilesAboveWorkingSetBudget`).
  - Payloadless immediate spans do not skip main-target composition
    (`DirectFirstDoesNotSkipMainComposeWithPayloadlessImmediateSpan`).
  - Texture-snapshot composition never calls `requiresTextureSnapshotPresentation()`,
    `takeSnapshot()`, or `takeSnapshotInterruptibly()` on main or offscreen renderers, draws via
    `drawTextureSnapshot`, and performs zero CPU bitmap uploads
    (`DirectFirstHandlesTextureCompositionWithoutReadbackFallback`,
    `DirectFirstUsesZeroReadbacksOnFilteredTextureComposition`).
- `//donner/editor/tests:editor_widget_unit_tests`, `//donner/editor/tests:menu_bar_presenter_tests`,
  and `//donner/editor/tests:render_worker_tests` cover `Auto` default selection, all four menu
  entries, and mode switching.
- Geode editor integration targets: `//donner/editor/tests:editor_window_tests_geode`,
  `//donner/editor/tests:layer_thumbnail_golden_tests_geode`,
  `//donner/editor/tests:render_worker_tests_geode`,
  `//donner/editor/tests:rnr_replay_tests_geode`, and
  `//donner/editor/tests:gl_rnr_replay_tests_geode`.
- `tools/ci/lint_lane.sh`, `tools/format/clang_format.sh -i`, and
  `python3 tools/cmake/gen_cmakelists.py --check`.
- `//donner/svg/compositor/benchmarks:compositor_mode_bench` (manual benchmark binary).

## Performance

Current-policy benchmark measurements remain pending under **Next Steps**.

`//donner/svg/compositor/benchmarks:compositor_mode_bench` measures TinySkia and Geode (`llvmpipe`
or native Metal/Vulkan) across `simple`, `medium`, `heavy_vector`, `heavy_filter`, and `splash`
scenes at 1280x720, 3840x2160, and 5120x2880 for `idle`, `drag`, `pan`, `zoom`, and `anim`
workloads across five modes:

- `direct` (no `CompositorController`), plus `filter-only` and `all` (`PromotionPolicy::Explicit`).
- `auto` (`PromotionPolicy::DirectFirst`, `preserveCompleteTileSet = true`, matching
  `RenderWorker`).
- `auto-payloadless` (`PromotionPolicy::DirectFirst`, `preserveCompleteTileSet = false`,
  diagnostic mode).

For Geode timing accuracy without introducing timed readbacks, `CompositorModeBench` calls
`GeodeDevice::waitForQueueIdle()` after each rendered Geode frame. Pixel hashing
via `takeSnapshot()` runs strictly outside the timed loop on `1280x720` `idle` frames; the
benchmark reports `readback_count`, `shared_tail_bytes`, retained memory, surface peak, and
frame-time quantiles against the 8.33 ms (120 Hz) budget.

## Alternatives Considered

- **Default to `Direct`:** Eliminates all tile memory on simple scenes, but loses caching wins on
  multi-primitive `<filter>` blurs and heavy static backgrounds during drag.
- **Default to `FilterOnly`:** Eliminates opacity/mask/bucket promotions, but eagerly allocates
  full-canvas static segment surfaces (3.52 MiB at 720p, 31.64 MiB at 4K, 56.25 MiB at 5K) and
  double-renders filter-free scenes with zero promoted layers.
