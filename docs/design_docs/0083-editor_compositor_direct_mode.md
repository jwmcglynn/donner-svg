# Design: Direct-First Editor Composited Rendering

**Status:** Draft
**Author:** Donner Contributors
**Model:** Not recorded
**Created:** 2026-12-30

## Summary

The editor currently defaults to `CompositedRenderingMode::On`, which promotes every `opacity < 1`,
`mix-blend-mode != normal`, `isolation: isolate`, `mask`, and `filter` element
(`MandatoryHintScope::All`), enables animation promotion, and enables `ComplexityBucketer` with
`minCostToBucket = 5`. Even when a scene has zero promoted layers, `CompositorController` eagerly
allocates a full-canvas offscreen segment surface during warmup. On simple, medium, and
resident-vector scenes, especially at 3840x2160 (33.2 MiB per RGBA8 surface) and 5120x2880
(59.0 MiB per RGBA8 surface), this spends substantial GPU memory and frame-time overhead on
backing textures that direct rendering avoids while staying comfortably under the 120 Hz frame
budget (8.33 ms).

This design adds a direct-first default mode (`CompositedRenderingMode::Auto`) and cleans up the
editor View-menu selector so `Auto` is the default while keeping explicit override and diagnostic
modes (`Direct`, `FilterOnly`, `All`). It extends [0025-composited_rendering](0025-composited_rendering.md)
without changing renderer pixel semantics or introducing any CPU readbacks, snapshots, or
re-uploads in ordinary rendering, composition, or presentation.

Tracking issue: #4010. Related issues: #1718 (renderer GPU working-set accounting), #2874 (bounds
for text, markers, images, and external `<use>` promotion), #1666 and #1712 (browser interaction
latency gates and tail latency).

## Goals

- Make `CompositedRenderingMode::Auto` the default editor mode, rendering simple, medium, and
  cheap vector scenes directly without allocating per-layer backing textures or redundant static
  segment surfaces when estimated frame cost stays well inside 8.33 ms (120 Hz).
- Preserve explicit diagnostic and override modes in the View menu and `RenderWorker`:
  `Auto` (default), `Direct`, `FilterOnly`, and `All`.
- Selectively promote and cache when caching genuinely pays off: expensive SVG `<filter>`
  subtrees, heavy static backgrounds behind actively dragged or edited subtrees, and complex
  isolated or masked subtrees whose inline redraw cost exceeds the promotion threshold and fits
  within the compositor working-set memory budget.
- Account for backend residency capability via `supportsTextureSnapshotCompositing()` (strictly
  decoupled from `requiresTextureSnapshotPresentation()`).
- Enforce explicit compositor working-set memory accounting (segment + layer GPU texture and CPU
  bitmap bytes, peak bytes, and eviction counters) and low-priority eviction bounds on large
  canvases (3840x2160 and 5120x2880).
- Maintain pixel-identical output across `Auto`, `Direct`, `FilterOnly`, and `All` modes with zero
  new CPU readbacks, snapshots, or re-uploads during ordinary rendering, composition, or
  presentation.
- Record real before/after benchmarks (p50/p95/p99 frame times vs 8.33 ms and working-set bytes)
  on TinySkia and Geode across simple, medium, heavy-vector, heavy-filter, and splash scenes.

## Non-Goals

- Changing renderer-level GPU buffer/texture pool accounting tracked in #1718.
- Implementing new bounds for text, markers, images, or external `<use>` promotion tracked in
  #2874.
- Adding any GPU-to-CPU readback, CPU bitmap upload, or presentation fallback.
- Altering SVG paint, filter, blend, mask, or anti-aliasing semantics.
- Introducing ML-based, per-user, or wall-clock-flapping promotion heuristics; mode and span
  classification remain deterministic functions of scene geometry, backend capability, and memory
  budget (wall-clock telemetry is diagnostic only).

## Next Steps

- Capture baseline TinySkia and Geode benchmarks with `//donner/svg/compositor/benchmarks:compositor_mode_bench`
  across simple, medium, heavy-vector, heavy-filter, and splash scenes at 1280x720, 3840x2160,
  and 5120x2880.
- Implement the deterministic direct-first `Auto` policy, memory working-set accounting and
  eviction bounds, and `CompositedRenderingMode` menu cleanup.
- Re-run benchmarks and targeted compositor + Geode editor integration suites, lint, format, and
  CMake checks.

## Implementation Plan

- [ ] Milestone 1: Baseline measurement
  - [x] Add `//donner/svg/compositor/benchmarks:compositor_mode_bench` covering TinySkia and Geode across
        simple, medium, heavy-vector, heavy-filter, and splash scenes at 1280x720, 3840x2160, and
        5120x2880 for idle, drag, pan, zoom, and animation workloads.
  - [ ] Capture baseline measurements for `Direct`, `FilterOnly`, and `All`.
- [ ] Milestone 2: Direct-first `Auto` policy and memory bounds
  - [ ] Add `CompositorPromotionPolicy` (or `directFirstAuto` config) to `CompositorConfig` with
        deterministic scene-cost estimation calibrated separately for GPU-resident vs CPU-raster
        backends via `supportsTextureSnapshotCompositing()`.
  - [ ] Skip eager full-canvas static-segment warmup and unnecessary per-layer backing allocations
        when `directFirstAuto` chooses direct rendering, preserving
        `composedFrameStandsInForTiles()` for `RenderWorker` full-canvas GPU presentation.
  - [ ] Fix `EstimateStaticSpanPresentationCost` so pixel area does not invert the cache-overhead
        comparison for plain solid fills.
  - [ ] Add compositor working-set memory accounting (peak retained bytes and eviction counts) and
        low-priority eviction of complexity buckets and non-filter cached layers when retained bytes
        exceed the working-set cap on large canvases.
- [ ] Milestone 3: Editor mode selector cleanup
  - [ ] Update `CompositedRenderingMode` to `{Auto, Direct, FilterOnly, All}` with `Auto` default,
        updating `EditorMenuModel`, `MenuBarPresenter`, `RenderWorker`, `EditorShell`, and unit
        tests.
- [ ] Milestone 4: Verification and after benchmarks
  - [ ] Add unit tests in `//donner/svg/compositor:compositor_tests` covering direct-first bypass,
        selective filter/heavy-scene promotion, working-set eviction bounds, zero CPU readbacks,
        and `Auto` vs `Direct` vs `FilterOnly` vs `All` pixel identity.
  - [ ] Re-run `compositor_mode_bench`, record before/after tables here, and run required test,
        lint, format, and CMake checks.

## Proposed Architecture

```mermaid
flowchart TD
  Doc["SVGDocument + RenderingInstanceComponent"] --> Eval["Deterministic Scene Cost Evaluator"]
  Cap["supportsTextureSnapshotCompositing()"] --> Eval
  Mem["Compositor Working-Set Budget"] --> Evict["Low-Priority Eviction"]
  Eval --> Mode{"directFirstAuto decision"}
  Mode -->|"No filters & est. cost <= direct budget"| Direct["Direct full-frame draw (0 tile allocations)"]
  Mode -->|"Expensive filter / heavy static bg / isolation > threshold"| Promote["Selective layer promotion + static segments"]
  Promote --> Mem
  Evict -->|"Evict buckets, then non-filter layers"| Direct
  Direct --> Present["Main renderer frame (composedFrameStandsInForTiles)"]
  Promote --> Compose["GPU-resident / CPU compose pass"]
  Compose --> Present
```

### Mode Matrix

| `CompositedRenderingMode` | View Menu Label | Default | Behavior |
| --- | --- | --- | --- |
| `Auto` | `Auto` | Yes | Direct-first heuristic: renders cheap/medium/non-filtered scenes directly; promotes expensive filters, heavy static backgrounds during interaction, and costly isolation subtrees within the working-set budget. |
| `Direct` | `Direct` | No | No `CompositorController`; every frame draws directly through `RendererDriver::drawInterruptibly`. |
| `FilterOnly` | `Filters Only` | No | Caches `<filter>` layers only; opacity/blend/mask render inline; animation promotion and complexity bucketing disabled. |
| `All` | `All` | No | Full compositing: `MandatoryHintScope::All`, animation promotion, and complexity bucketing. |

### Cost and Memory Policy

The heuristic uses only deterministic geometry, effect, and canvas-dimension inputs plus the
backend's `supportsTextureSnapshotCompositing()` capability (never wall-clock timing and never
`requiresTextureSnapshotPresentation()`):

- **Scene-level direct-first gate:** In `Auto` mode, when the document has no expensive `<filter>`
  and its deterministic full-frame draw cost estimate stays within the 120 Hz direct-render budget
  (target well under 8.33 ms, leaving headroom for editor UI and presentation), `CompositorController`
  draws directly into the main renderer target without allocating any tile or layer offscreens.
- **Selective promotion:** When the scene contains `<filter>` elements or exceeds the direct-frame
  budget, `CompositorController` promotes only the qualifying layers (filters, heavy static
  backgrounds behind an active drag target, or high-cost isolated subtrees) and keeps cheap
  non-filtered layers inline.
- **Backend calibration:** GPU-resident backends (`supportsTextureSnapshotCompositing() == true`)
  replay cached paths and pipelines at far lower per-draw/per-verb cost than software rasterizers,
  so their direct-mode draw-op/verb thresholds are higher while per-surface VRAM cost at 4K/5K is
  penalized appropriately.
- **Working-set accounting and eviction:** `CompositorController` tracks current and peak retained
  compositor bytes (segment + layer CPU bitmaps and GPU textures) plus eviction counts. When
  retained bytes exceed the configured working-set cap, low-priority tiles are evicted in order:
  complexity buckets first, then non-filter mandatory layers, degrading cleanly to direct drawing
  for evicted content while preserving GPU residency.

## Security / Privacy

- Untrusted SVG documents cannot force unbounded compositor surface allocation: direct-first
  avoids allocating backing surfaces for simple/medium documents, and working-set eviction plus
  `RendererSurfaceBudget` bound retained surfaces on large canvases and complex documents.
- Ordinary rendering, composition, and presentation introduce zero GPU-to-CPU readbacks, snapshots,
  or re-uploads.

## Testing and Validation

- `//donner/svg/compositor:compositor_tests` (covers `Auto` direct-first bypass, selective
  promotion for filters and heavy scenes, working-set peak/eviction accounting, mixed
  GPU-composition/CPU-handoff capability, failed GPU capture, and pixel identity).
- `//donner/editor/tests:view_menu_visibility_tests`, `//donner/editor/tests:menu_bar_presenter_tests`,
  and `//donner/editor/tests:render_worker_tests` (covers all four `CompositedRenderingMode`
  variants, default `Auto`, and pixel identity across modes).
- Geode editor integration targets: `//donner/editor/tests:editor_window_tests_geode`,
  `//donner/editor/tests:layer_thumbnail_golden_tests_geode`,
  `//donner/editor/tests:render_worker_tests_geode`,
  `//donner/editor/tests:rnr_replay_tests_geode`, and
  `//donner/editor/tests:gl_rnr_replay_tests_geode`.
- `tools/ci/lint_lane.sh` (includes `supportsTextureSnapshotCompositing()` /
  `requiresTextureSnapshotPresentation()` decoupling check and design-doc provenance/index checks),
  `tools/format/clang_format.sh -i`, and `python3 tools/cmake/gen_cmakelists.py --check`.
- `//donner/svg/compositor/benchmarks:compositor_mode_bench` (manual/perf) for before/after measurements.

## Performance

Before/after benchmark tables will be populated here from `compositor_mode_bench` runs on TinySkia
and Geode once measured.

## Alternatives Considered

- **Default to `Direct` (`Off`):** Eliminates all tile memory on simple scenes, but loses caching
  for expensive multi-primitive `<filter>` blurs and heavy static backgrounds during drag.
- **Default to `FilterOnly`:** Eliminates opacity/mask/bucket promotions, but still allocates
  full-canvas static segment surfaces even for simple filter-free scenes and has no low-priority
  working-set eviction on 4K/5K canvases.
