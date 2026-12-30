# Design: Direct-First Editor Composited Rendering

**Status:** Draft (implementation and headless software-Vulkan/TinySkia benchmarks complete; PR validation in progress)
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

- Re-run `compositor_mode_bench` on native hardware GPUs (Metal/Vulkan) to complement the headless
  software-Vulkan (`llvmpipe`) and TinySkia baselines recorded below.
- Investigate pre-existing cross-mode hash differences on `splash` and TinySkia `medium` /
  `heavy_filter` (where `Auto` matches `FilterOnly`).
- Finish CI review and PR validation for #4010.

## Implementation Plan

- [x] Milestone 1: Baseline measurement
  - [x] Add `//donner/svg/compositor/benchmarks:compositor_mode_bench` covering TinySkia and Geode
        across `simple`, `medium`, `heavy_vector`, `heavy_filter`, and `splash` scenes at
        1280x720, 3840x2160, and 5120x2880 for `idle`, `drag`, `pan`, `zoom`, and `anim`.
  - [x] Capture baseline measurements for `direct`, `filter-only`, and `all`.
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
  - [x] Record measured before/after benchmark tables below.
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
| `Auto` | `Auto` | Yes | `PromotionPolicy::DirectFirst`, `MandatoryHintScope::FilterOnly`, `autoPromoteAnimations = false`, `complexityBucketing = true` (`minCostToBucket = 48`). Renders cheap/non-filtered scenes directly with zero tile memory; selectively promotes filters and heavy scenes within the working-set budget. |
| `Direct` | `Direct` | No | No `CompositorController`; every frame renders directly through `RendererDriver::drawInterruptibly`. |
| `FilterOnly` | `Filters Only` | No | Legacy `Explicit` policy: caches `<filter>` layers only; animation promotion and complexity bucketing disabled. |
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
  full-canvas offscreen allocation (3.69 MiB at 720p, 33.2 MiB at 4K, 59.0 MiB at 5K) and the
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
  exceeds the cap, `evictForWorkingSetBudget` releases payloads and marks slots
  `budgetImmediate = true` in three passes: complexity-bucket-only layers, filter-free non-active
  layers, and largest immediate-safe static segments.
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

Measured on Linux x86_64 (`-c opt`, headless), TinySkia CPU rasterizer and Geode over headless
software Vulkan (`llvmpipe` via `VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json`). Because
`llvmpipe` executes Vulkan shaders on CPU rather than a discrete/integrated GPU, absolute Geode
frame times reflect CPU-emulated rasterization; memory counts and relative direct-vs-cached ratios
reflect the compositor policy directly. Every row recorded `readback_count=0` and
`shared_tail_bytes=0`. `CompositorModeBench` calls `GeodeDevice::waitForQueueIdle()` after warmup
and each timed Geode frame to drain submitted GPU work without introducing timed readbacks; the
recorded tables below capture the earlier run before that synchronization was added (re-capture on
native GPU hardware remains open under Next Steps).

Note: `3840x2160 heavy_filter drag` `auto` reflects immediate static-segment behavior for solid
backgrounds when `activeHints_` is empty and `preserveCompleteTileSet` is false (the standalone
`CompositorController` default); immediate redraw trades higher `llvmpipe` frame time (`16.82 ms`
vs `8.25 ms` at 720p, `92.40 ms` vs `37.21 ms` at 4K) for `69%` less retained memory (`14.95 MB`
vs `48.12 MB` at 4K). `RenderWorker` enables `preserveCompleteTileSet = true` so filtered scenes
keep tile-level reuse and avoid that slower redraw. On `Geode 5120x2880 simple idle`, `direct` and
`filter-only` medians reflect `llvmpipe` command-buffer batching (with `478.3 ms` max and
`271.1 ms` p95 spikes), whereas `auto` records synchronous completion (`160.14 ms`).

### 1280x720 (`--iterations=10 --warmup=2`)

| Backend | Scene | Workload | `direct` p50 / mem | `filter-only` p50 / mem | `all` p50 / mem | `auto` p50 (p95) / mem |
| --- | --- | --- | --- | --- | --- | --- |
| Geode | `simple` | `idle` | 19.29 ms / 0 B | 40.01 ms / 3.69 MB | 17.30 ms / 3.93 MB | **15.94 ms** (19.59) / **0 B** |
| Geode | `medium` | `idle` | 78.67 ms / 0 B | 163.01 ms / 3.69 MB | 16.13 ms / 6.61 MB | **75.90 ms** (79.11) / **0 B** |
| Geode | `heavy_vector` | `idle` | 39.13 ms / 0 B | 77.48 ms / 3.69 MB | 79.77 ms / 3.69 MB | **37.87 ms** (41.64) / **0 B** |
| Geode | `heavy_vector` | `drag` | 40.41 ms / 0 B | 5.67 ms / 3.74 MB | 4.27 ms / 3.74 MB | **4.77 ms** (8.86, 1/10 > 8.33) / **3.74 MB** |
| Geode | `heavy_vector` | `anim` | 48.21 ms / 0 B | 88.32 ms / 3.69 MB | 15.45 ms / 3.77 MB | **42.99 ms** (45.46) / **0 B** |
| Geode | `heavy_filter` | `idle` | 176.08 ms / 0 B | 9.07 ms / 5.68 MB | 13.31 ms / 5.38 MB | **15.67 ms** (26.15) / **1.99 MB** (-65%) |
| Geode | `heavy_filter` | `drag` | 180.30 ms / 0 B | 8.25 ms / 5.38 MB | 12.36 ms / 5.38 MB | **16.82 ms** (19.58) / **1.69 MB** (-69%) |
| Geode | `splash` | `idle` | 112.94 ms / 0 B | 4.32 ms / 6.66 MB | 25.34 ms / 8.95 MB | **14.71 ms** (18.78) / **5.57 MB** (-38% vs `all`) |
| TinySkia | `simple` | `idle` | 26.32 ms / 0 B | 53.28 ms / 3.69 MB | 24.63 ms / 3.93 MB | **25.87 ms** (26.21) / **0 B** |
| TinySkia | `medium` | `idle` | 146.61 ms / 0 B | 298.02 ms / 3.69 MB | 59.44 ms / 6.61 MB | **39.18 ms** (39.66) / **6.76 MB** |
| TinySkia | `heavy_vector` | `idle` | 17.12 ms / 0 B | 35.97 ms / 3.69 MB | 35.88 ms / 3.69 MB | **17.79 ms** (18.17) / **0 B** |
| TinySkia | `heavy_vector` | `drag` | 20.36 ms / 0 B | 21.88 ms / 3.74 MB | 21.78 ms / 3.74 MB | **22.27 ms** (22.51) / **3.74 MB** |
| TinySkia | `heavy_vector` | `anim` | 47.03 ms / 0 B | 91.90 ms / 3.69 MB | 48.25 ms / 3.77 MB | **49.21 ms** (50.22) / **0 B** |
| TinySkia | `heavy_filter` | `idle` | 185.63 ms / 0 B | 33.93 ms / 5.68 MB | 51.97 ms / 5.38 MB | **14.64 ms** (14.76) / **1.99 MB** (-65%) |
| TinySkia | `heavy_filter` | `drag` | 192.58 ms / 0 B | 32.22 ms / 5.38 MB | 53.22 ms / 5.38 MB | **12.98 ms** (13.11) / **1.69 MB** (-69%) |
| TinySkia | `splash` | `idle` | 170.88 ms / 0 B | 40.16 ms / 6.66 MB | 100.34 ms / 8.95 MB | **40.11 ms** (40.29) / **6.66 MB** |

### Large Canvases: 3840x2160 and 5120x2880 (`--iterations=5 --warmup=1..2`)

| Backend | Size | Scene | Workload | `direct` p50 / mem / surf peak | `filter-only` p50 / mem / surf peak | `all` p50 / mem / surf peak | `auto` p50 / mem / surf peak |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Geode | 3840x2160 | `simple` | `idle` | 72.86 ms / 0 B / 66.4 MB | 152.57 ms / 33.18 MB / 99.5 MB | 70.88 ms / 35.31 MB / 66.4 MB | **68.16 ms / 0 B / 66.4 MB** |
| TinySkia | 3840x2160 | `simple` | `idle` | 225.87 ms / 0 B / 66.4 MB | 461.09 ms / 33.18 MB / 132.7 MB | 229.77 ms / 35.31 MB / 100.1 MB | **226.31 ms / 0 B / 66.4 MB** |
| Geode | 5120x2880 | `simple` | `idle` | 0.08 ms (max 478.3) / 0 B / 118.0 MB | 0.36 ms (p95 271.1) / 58.98 MB / 176.9 MB | 119.99 ms / 62.77 MB / 118.0 MB | **160.14 ms / 0 B / 118.0 MB** |
| TinySkia | 5120x2880 | `simple` | `idle` | 409.53 ms / 0 B / 118.0 MB | 854.81 ms / 58.98 MB / 235.9 MB | 555.07 ms / 62.77 MB / 177.9 MB | **422.37 ms / 0 B / 118.0 MB** |
| Geode | 3840x2160 | `heavy_filter` | `drag` | 1868.13 ms / 0 B / 96.5 MB | 37.21 ms / 48.12 MB / 33.2 MB | 59.49 ms / 48.13 MB / 66.4 MB | **92.40 ms / 14.95 MB (-69%) / 33.2 MB** |
| TinySkia | 3840x2160 | `heavy_filter` | `drag` | 1657.02 ms / 0 B / 80.1 MB | 279.09 ms / 48.12 MB / 33.2 MB | 467.44 ms / 48.13 MB / 66.4 MB | **99.48 ms / 14.95 MB (-69%) / 33.2 MB** |

### Pixel Hash Observations

- On Geode, `simple`, `medium`, `heavy_vector`, and `heavy_filter` produce identical 1280x720 idle
  FNV-1a hashes across `direct`, `filter-only`, `all`, and `auto`.
- On TinySkia, `simple` and `heavy_vector` match across all four modes. On `heavy_filter` and
  `splash`, `auto` matches `filter-only` identically (`373f4fb34b4b4960` and `03ffadf73a922a76`).
- Cross-mode hash differences remain on `splash` (both backends) and TinySkia `medium` /
  `heavy_filter` across `direct`, `filter-only`, and `all` (`Auto` inherits `FilterOnly` scope on
  `splash` and `heavy_filter`, and matches `medium` selective layer behavior). Investigating those
  differences is tracked separately from `DirectFirst` policy gating.

## Alternatives Considered

- **Default to `Direct`:** Eliminates all tile memory on simple scenes, but loses 10x-50x caching
  wins on multi-primitive `<filter>` blurs and 8x-10x wins on heavy static backgrounds during drag.
- **Default to `FilterOnly`:** Eliminates opacity/mask/bucket promotions, but eagerly allocates
  full-canvas static segment surfaces (3.69 MB at 720p, 33.18 MB at 4K, 58.98 MB at 5K) and
  double-renders filter-free scenes with zero promoted layers.
