# Design: Memory, Heap-Allocation, and Stack-Depth Monitoring

**Status:** Draft
**Author:** Not attributed
**Model:** Withheld
**Created:** 2026-12-30
**Tracking:** [#4023](https://github.com/jwmcglynn/donner-svg/issues/4023)

## Summary

- Define a cohesive measurement, CI enforcement, and optimization plan for Donner's runtime heap
  allocations, process memory footprint, call-stack depth, and inline-backed core containers.
- Build on existing repository primitives (`HeapSizeHistogram`, `MemoryAttribution`, the
  `donner::benchmarks::parse_allocations` tracker in `SvgParseAllocationTracker.h`, the
  `donner::benchmarks::allocations` tracker in `AllocationTracker.h`, `ParseProcStatusKilobytes`,
  `SmallVector`, `RcString`, `VectorMap`, and `VectorSet`) without bloating shipping builds,
  Donner Tiny, or sanitizer lanes.
- Track progress under [issue #4023](https://github.com/jwmcglynn/donner-svg/issues/4023).

## Goals

- Provide deterministic, opt-in allocation and memory instrumentation measuring total allocation
  count, total requested bytes, live/peak heap bytes, power-of-two size histograms, large-block
  attribution tags, process RSS / `VmHWM` (on platforms that expose them), and per-pipeline-stage
  breakdowns (XML parse, CSS parse, SVG DOM, Style, Layout, Shape, Text, ShadowTree, Filter, Paint,
  RenderingContext, renderer draw, and steady-state re-render frames).
- Keep global allocator replacement strictly isolated to dedicated test/benchmark binaries excluded
  from ordinary correctness tests, sanitizer lanes, and shipping artifacts.
- Measure static stack-frame sizes and runtime stack high-water marks under constrained thread
  stacks (256 KiB to 512 KiB, with separate non-ASan and ASan budgets), and verify deep-nesting
  (100 to 10,000 levels) and cycle inputs across parsers, DOM/systems, text, references, filters,
  paint servers, path operations, and renderers fail gracefully or traverse iteratively.
- Use measured allocation-size histograms and per-stage baselines to drive prioritized before/after
  optimizations: broader `SmallVector<T, N>` adoption, a mutable `SmallString<N>` counterpart
  alongside `RcString`, and inline-backed associative containers (`SmallFlatMap<K, V, N>` /
  `SmallFlatSet<K, N>`) where hot small lookups justify them.
- Preserve Donner Tiny binary-size budgets, cold-ECS memory efficiency, exception-free compilation
  (no `throw`/`try`/`catch`), zero `std::any`, public API boundaries (no ECS/EnTT leakage),
  `UTILS_LIFETIME_BOUND` view-lifetime safety, and GPU residency (zero new CPU readbacks).

## Non-Goals

- Replacing the system allocator (`malloc`/`free`) in production libraries, CLI binaries, or the
  editor.
- Introducing C++ exceptions, `std::any`, or ECS/EnTT types in public APIs.
- Reintroducing direct source-backed XML string slices or post-parse compacting intern modes
  rejected in [0063-parse_string_finalization.md](0063-parse_string_finalization.md).
- Adding CPU snapshot, readback, or bitmap re-upload paths to ordinary GPU rendering or
  compositor presentation.
- Placing large inline-buffered containers on the call stack inside recursive functions.
- Speculatively rewriting cold containers or ubiquitous ECS components without before/after
  measurements showing net improvement in allocations, peak heap, or RSS.

## Next Steps

- Build the isolated memory-monitoring library, CLI/report tool, and CI ceiling tests under
  `//donner/benchmarks` (registered in `//tools/ci:sanitizer_allocator_exclusions`).
- Add static stack-frame auditing, constrained-stack pthread tests, and adversarial deep-nesting
  and cycle tests across XML, CSS, SVG DOM/systems, text, references, filters, paint servers, path
  ops, and renderers.
- Capture full baseline numbers per pipeline stage and allocation-size bucket, rank top offenders,
  and land measured before/after container/allocation PRs.

## Implementation Plan

- [ ] Milestone 1: Design and baseline inventory
  - [x] File tracking [issue #4023](https://github.com/jwmcglynn/donner-svg/issues/4023)
  - [ ] Land this design doc with index and Doxygen navigation entries
- [ ] Milestone 2: Heap and memory monitoring harness and benchmarks
  - [ ] Add isolated `//donner/benchmarks:memory_profile_types` and
        `//donner/benchmarks:memory_profile_tracker` (allocator-replacement wrapper kept strictly
        test/bench-only, excluded from ASan/UBSan and production targets)
  - [ ] Record allocation count, total requested bytes, free count, live/peak requested bytes,
        power-of-two size histogram (including exact counts and bytes per bucket), peak live block
        size, `malloc_usable_size` when available, and process RSS / `VmHWM` on Linux
  - [ ] Track nested per-pipeline-stage scopes without altering production ABI when disabled
  - [ ] Add benchmark binary and CI ceiling tests covering cold parse, full initial render across
        all stages, and steady-state re-render frames (no-op and single-attribute mutation)
  - [ ] Register allocator-replacing test targets in `//tools/ci:sanitizer_allocator_exclusions`
        and document platform differences in RSS/usable-size reporting
- [ ] Milestone 3: Stack usage auditing and unbounded-recursion verification
  - [ ] Add static stack-frame audit tooling (`-Wframe-larger-than` / `-fstack-usage` check) with
        allowlisted known-large frames and a CI target or lint check
  - [ ] Add constrained-stack pthread runner helper (256 KiB and 512 KiB stacks, distinct non-ASan
        and ASan thresholds) with stack canary / high-water-mark measurement
  - [ ] Add adversarial deep-nesting (100, 1,000, and 10,000 levels) and cycle stress tests across
        XML parser, CSS parser/math/variable substitution, SVG DOM/tree observer, `<tspan>`
        nesting, `<use>` chains and cycles, `<filter>` chains and cycles, `<linearGradient>` /
        `<pattern>` `href` chains and cycles, path operations / Bezier subdivision, and renderer
        traversal
  - [ ] Convert any discovered unbounded recursion to iterative heap-backed traversal or explicit
        bounded depth limits (no exceptions)
- [ ] Milestone 4: Container improvements and measured optimization PRs
  - [ ] Harden `SmallVector<T, N>` (rvalue `push_back`, `reserve`, over-aligned storage via
        `std::align_val_t`, optional shared out-of-line growth audit against code size)
  - [ ] Add `SmallString<N>` for mutable short-lived string building (attribute, CSS, path, and
        formatting paths) with `UTILS_LIFETIME_BOUND` views and zero-copy or direct conversion to
        `RcString`
  - [ ] Add `SmallFlatMap<K, V, N>` and `SmallFlatSet<K, N>` backed by inline storage plus
        `VectorMap`/`VectorSet`'s shared out-of-line buffer growth (`GrowVectorBuffer` /
        `FreeVectorBuffer`) to limit template codegen bloat
  - [ ] Capture baseline histogram and per-stage profiles, then ship prioritized PRs converting hot
        `std::vector`, mutable `std::string`, and small `std::map`/`std::unordered_map`/
        `std::set`/`std::unordered_set` sites (such as `AttributesComponent`,
        `XMLNamespaceContext`, `PropertyRegistry::unparsedProperties`, and hot per-frame maps)
        with before/after metrics and binary-size checks
- [ ] Milestone 5: Documentation and finalization
  - [ ] Add developer documentation for profiling memory, stack frames, and choosing containers
  - [ ] Condense this design doc to an implemented summary once all milestones land

## Background

Donner already contains several building blocks for memory and stack discipline:

- `donner/base/MemoryAttribution.h` is always compiled in (not behind
  `DONNER_HEAP_SIZE_HISTOGRAM`). It provides `MemoryCategory` / `MemoryStage` (`ScopedHeapDelta`)
  counters; its `mallinfo()` reads are `#ifdef __EMSCRIPTEN__` only (on Linux, `LiveHeapBytes()`
  returns `-1` and `FillProcessTotals()` is a no-op).
- `donner/base/HeapSizeHistogram.h` is gated by `DONNER_HEAP_SIZE_HISTOGRAM` (off in shipping
  builds) and wraps `-Wl,--wrap=malloc,--wrap=free,--wrap=calloc,--wrap=realloc` using
  `malloc_usable_size` to populate a 32-bucket live-size histogram and `AllocTag` large-block table
  (`ScopedAllocTag`).
- `donner/benchmarks/SvgParseAllocationTracker.h` (`donner::benchmarks::parse_allocations::Scope`
  / `Snapshot`) provides a generation-tagged global `operator new`/`operator delete` override with
  exact live and peak requested C++ byte accounting, isolated in dedicated test targets listed in
  `//tools/ci:sanitizer_allocator_exclusions` (ASan/UBSan exclusions).
- `donner/svg/renderer/benchmarks/AllocationTracker.h` (`donner::benchmarks::allocations::Scope`
  / `Snapshot`) provides a lighter atomic call/byte counter for timed microbenchmarks where lock
  serialization and headers would perturb wall-clock timings.
- `donner/svg/renderer/benchmarks/ProcStatusParser.h` provides `ParseProcStatusKilobytes` for
  strict parsing of Linux `/proc/self/status` KiB fields (already used by
  `EngineCompareBench.cc`).
- `donner/base/SmallVector.h` provides inline-backed vector storage, `donner/base/RcString.h`
  provides copy-on-write strings with 31-byte SSO on 64-bit little-endian targets, and
  `donner/base/VectorMap.h` / `donner/base/VectorSet.h` provide contiguous associative containers
  with type-erased out-of-line growth to minimize template code bloat.
- `donner/base/tasks/tests/WorkerStack_tests.cc` measures real thread stack bounds and headroom
  using `CurrentStackPosition()`, `CurrentThreadStackBounds()`, and `StackRemaining()` (using
  `__builtin_alloca` so synthetic test stack consumption stays on the real stack under ASan).
- Existing depth limits include `XMLParser::Options::maxNestingDepth` (default 256, iterative
  element stack), `XMLParser::Options::maxEntityDepth` (default 64), CSS math parser depth 64,
  WGSL parser nesting 16, and bounded Bezier/cubic subdivision depths. However, there is no unified
  cross-subsystem deep-nesting/cycle stack suite or static frame-size audit yet.

Gaps motivating this design:

1. No single benchmark/test harness combines allocation counts, requested and usable bytes,
   power-of-two size histograms, per-pipeline-stage attribution, RSS/`VmHWM`, and steady-state
   re-render frames.
2. `SmallVector<T, N>` lacks rvalue `push_back`, `reserve`, and over-aligned heap allocation
   handling (`alignof(T) > __STDCPP_DEFAULT_NEW_ALIGNMENT__`).
3. No mutable `SmallString<N>` exists for temporary formatting/building without `std::string`
   heap churn when buffers exceed `std::string`'s ~15-byte SSO yet stay under 64-256 bytes.
4. Hot element- and frame-local associative maps still use node-based `std::map` / `std::set` /
   `std::unordered_map` / `std::unordered_set` (for example, `AttributesComponent` maintains both a
   `std::map` and a `std::set` on elements that carry attributes, allocating two tree nodes per
   attribute, plus a duplicate `xml::XMLQualifiedName` inside `Storage`).
5. Even already-iterative tree helpers (such as `TreeObserver.cc`'s explicit-stack depth and delta
   traversals) and deep reference chains lack systematic constrained-stack regression coverage across
   all subsystems.

## Requirements and Constraints

- **Allocator isolation:** Any translation unit replacing global `operator new`/`operator delete`
  must live in a dedicated `testonly` or `manual` target listed in
  `//tools/ci:sanitizer_allocator_exclusions` (which feeds `asan_exclusions` and `ubsan_exclusions`;
  verify TSan target lists separately so no TSan target links it). No production library or
  ordinary unit test may depend on it transitively; adding a mechanical dependency audit for this
  rule is part of Milestone 2.
- **Zero production/Tiny overhead:** The new profiling harness is `testonly = True` and omitted
  unless linked by an explicit measurement target, so shipping code carries zero extra runtime
  branches, mutexes, or template bloat from it (unlike the always-compiled `MemoryAttribution.h`
  counters). Binary-size checks (`donner/editor/wasm/wasm_package_size_tests.py` and
  `tools/ci/native_linked_size.py`) catch linked-size regressions; adding a planned Milestone 2
  dependency audit will verify profiler headers stay out of shipping graphs.
- **Timed-benchmark separation:** Wall-clock timing benchmarks keep using the lightweight tracker
  or uninstrumented binaries so allocation headers and locks never distort latency measurements.
- **Language & API hygiene:** No C++ exceptions (`throw`/`try`/`catch`), no `std::any`, no ECS or
  EnTT types in public headers, and `UTILS_LIFETIME_BOUND` on all non-owning view/pointer accessors
  per issue #603.
- **Binary size:** Every container conversion touching headers reachable by Donner Tiny or Wasm
  editor builds checks linked/compressed size impacts (see
  `donner/editor/wasm/wasm_package_size_tests.py` and `tools/ci/native_linked_size.py`).
- **Stack safety:** Do not put large inline buffers (e.g., `SmallVector<LargeStruct, 64>` or
  `SmallString<1024>`) on the stack in recursive functions or deep call chains. Prefer heap-backed
  worklists for arbitrary-depth traversals.
- **Cold ECS footprint:** Never inflate ubiquitous ECS components with unused inline arrays such
  that peak heap or RSS grows across large documents. Measure both allocation count and peak live
  bytes/RSS on small, medium, and large SVGs before keeping a change.
- **GPU residency:** No new CPU readback, staging copy, or bitmap re-upload in ordinary rendering or
  compositing paths.

## Proposed Architecture

### 1. Memory Profiling Harness (`//donner/benchmarks`)

Split into two clean layers so ordinary tests stay sanitizer-clean:

- **Pure data & scope API (`memory_profile_types`, `testonly = True`)**: POD snapshot structs
  (`StageAllocationStats`, `AllocationBucket`, `ProcessMemoryStats`, `MemoryProfileSnapshot`), enum
  `PipelineStage`, zero global allocator overrides, safe to link anywhere in tests/benchmarks.
- **Isolated allocator interceptor (`memory_profile_tracker`, `testonly = True`,
  `alwayslink = 1`)**: Dedicated global `operator new`/`operator delete` replacement compiled into
  a single `.cc` translation unit, excluded from ASan/UBSan via
  `//tools/ci:sanitizer_allocator_exclusions`.
  - Tracks per-generation process totals and per-active-stage deltas via a fixed-capacity
    thread-local stage stack (`kMaxStageStackDepth = 16`) with constant-initialized storage so early
    static-init allocations never recurse or trigger guard variables.
  - Records exact requested bytes (`size`, excluding tracker header and alignment padding),
    largest allocation size, and a 32-bucket power-of-two histogram (bucket 0 holds sizes 0 and 1;
    bucket `k` for `1 <= k < 31` holds `[2^k, 2^(k+1))`; bucket 31 holds `>= 2^31`), tracking
    allocation count, total requested bytes, live bytes, and peak live bytes per bucket.
  - Samples OS process memory (`VmRSS` and `VmHWM` from `/proc/self/status` on Linux via
    `ParseProcStatusKilobytes` using a stack buffer to avoid heap allocations;
    `mach_task_basic_info` on macOS; returning `available = false` on unsupported platforms so
    ceilings never misinterpret missing data as zero usage).
  - Rejects overlapping root capture scopes via `std::abort` (no exceptions) and counts/ignores
    frees belonging to untracked or prior generations.
  - Note on `std::malloc` allocations (e.g., C libraries like FreeType/HarfBuzz/zlib): global
    `operator new` captures C++ heap activity only; RSS/`VmHWM` captures whole-process growth. On
    ELF/lld/Emscripten toolchains (not Apple ld64),
    `-DDONNER_HEAP_SIZE_HISTOGRAM -Wl,--wrap=malloc,--wrap=free,--wrap=calloc,--wrap=realloc`
    remains available via `HeapSizeHistogram` for targeted C-library investigations.

```mermaid
flowchart LR
  Bench["Memory bench / ceiling test"] --> Scope["ProfileScope (per-stage)"]
  Scope --> Types["memory_profile_types (POD, no overrides)"]
  Bench --> Tracker["memory_profile_tracker (global new/delete)"]
  Tracker --> Hist["32-bucket size histogram"]
  Tracker --> Stages["Per-stage alloc/byte/live/peak counters"]
  Bench --> Proc["OS RSS / VmHWM reader"]
```

### 2. Per-Pipeline-Stage Measurement

Stages cover Donner's pipeline without leaking ECS types into public headers:

- `XmlParse`
- `CssParse`
- `SvgDom`
- `Style`
- `Layout`
- `Shape`
- `Text`
- `ShadowTree`
- `Filter`
- `Paint`
- `RenderingContext`
- `RendererDraw` (TinySkia and Geode measured separately in their respective binaries)
- `RerenderNoOp` (steady-state second draw with no mutation)
- `RerenderMutate` (single attribute/transform mutation followed by re-draw)

Diagnostic tooling note: per-stage instrumentation hooks in tests drive existing subsystem entry
points directly where public/internal APIs allow, and do not add runtime profiling branches into
shipping production functions.

### 3. Stack Usage Audit and Recursion Hardening

Three complementary checks:

1. **Static frame audit**: Compile selected targets with `-Wframe-larger-than=<limit>` (e.g.,
   8 KiB warning / 16 KiB default ceiling for non-allowlisted functions, with `-fstack-usage`
   report generation for deep triage). Large existing frames are either shrunk (moving large
   buffers to heap or smaller inline capacities) or recorded in a reviewed allowlist.
2. **Runtime constrained-stack runner**: Spawn a `pthread` with explicit stack sizes (256 KiB and
   512 KiB, rounded up to page size and above `PTHREAD_STACK_MIN`), paint the writable stack area
   with a canary pattern or record stack-pointer deltas via `__builtin_alloca`-anchored probes
   (avoiding ASan fake-stack distortion), and measure peak stack consumed on the thread. Define
   separate thresholds for non-ASan vs ASan builds (ASan enlarges stack frames substantially).
3. **Adversarial deep-nesting and cycle corpus**: Parameterized tests exercising 100, 1,000, and
   10,000 nesting levels and direct/indirect cycles across:
   - XML elements, comments, entities, and incremental source edits
   - CSS blocks, selector lists, `calc()` / math expressions, and custom-property `var()` chains
   - SVG DOM / `TreeObserver` / `StyleSystem` / `LayoutSystem` / `ShapeSystem`
   - Nested `<tspan>` and `<textPath>` chains
   - `<use>` shadow trees, mutual `<use>` cycles, and deep `<use>` reference chains
   - `<filter>` `in`/`result`/`href` chains and cycles
   - `<linearGradient>`, `<radialGradient>`, `<pattern>`, `<clipPath>`, and `<mask>` `href` chains
     and cycles
   - Path parsing, Bezier flattening, arc-length subdivision, and `PathOps`
   - Renderer draw traversal (TinySkia, and Geode where applicable)

Every unbounded recursive path discovered by these tests is converted either to an explicit
heap-backed iterative stack or to a documented hard depth limit returning an explicit error/status
or skipping further expansion without throwing exceptions or overflowing the stack.

### 4. Inline-Backed Container Strategy

Choose containers empirically using allocation-size histograms and cold-vs-hot cardinality:

| Workload | Preferred container | Why |
| --- | --- | --- |
| Small/medium hot vector, short-lived or known small cardinality | `SmallVector<T, N>` (tuned to p90/p95 from histograms) | Eliminates heap call for common case without inflating cold structs |
| Mutable temporary string building (formatting, CSS/path/attr assembly) | `SmallString<N>` (inline `char[N]`, NUL-terminated, heap fallback, convertible to `RcString` / `std::string_view` with `UTILS_LIFETIME_BOUND`) | Eliminates `std::string` heap churn in the 16..N byte range where `std::string` SSO spills |
| Immutable shared/DOM strings | `RcString` (existing 31-byte SSO + refcounted backing) | Avoids copies across DOM/style/render; evaluate `shared_ptr<vector<char>>` indirection separately |
| Hot small associative lookup (typically <= 16 entries, unordered OK) | `SmallFlatMap<K, V, N>` / `SmallFlatSet<K, N>` (inline storage + `detail::GrowVectorBuffer` / `FreeVectorBuffer` spill) | Replaces node-based `std::map`/`std::unordered_map` allocations while keeping template codegen compact |
| Medium/large dynamic associative lookup (> ~32 entries, lookup-dominant) | `VectorMap`/`VectorSet` or hash map (only after profiling proves O(N) scan dominates) | Avoids quadratic blowup on adversarial inputs |

Container API invariants:

- All inline-backed containers handle over-aligned types (`std::align_val_t` when
  `alignof(T) > __STDCPP_DEFAULT_NEW_ALIGNMENT__`).
- Zero C++ exceptions and zero `std::any`.
- Non-owning accessors (`data()`, `c_str()`, `view()`, `operator std::string_view()`, `begin()`,
  `end()`, `entries()`, `findValue()`) carry `UTILS_LIFETIME_BOUND`.
- Shared out-of-line buffer growth (`GrowVectorBuffer` / `FreeVectorBuffer`) is used where possible
  to avoid template bloat in Donner Tiny and Wasm builds.
- Container unit tests include move/copy/self-assignment, spill transitions (N-1, N, N+1),
  destruction counting for non-trivial types, over-aligned types, lifetime-bound compile checks
  where applicable, and randomized differential fuzzing against `std::map`/`std::unordered_map`/
  `std::string`.

## Performance

- Baselines are captured on clean, optimized builds (`-c opt`) with deterministic synthetic SVGs
  (empty, repeated attributes, deep tree, heavy CSS, text-heavy, filter/gradient-heavy) plus
  `donner_splash.svg`.
- Regression ceilings in CI use conservative headroom (matching `SvgParseAllocation_tests.cc`
  conventions) to catch order-of-magnitude regressions, quadratic copies, and accidental per-frame
  allocations without flaking on standard-library layout differences across platforms.
- Every optimization PR records exact before/after numbers: allocation calls, total requested bytes,
  peak live requested bytes, RSS/`VmHWM` (where available), steady-state re-render allocations, and
  Donner Tiny / Wasm size delta when headers reachable by those targets change.

## Security / Privacy

- Deep-nesting and cycle stress tests directly mitigate stack-exhaustion DoS crashes on untrusted
  SVG, CSS, XML, and path inputs.
- Enforcing `UTILS_LIFETIME_BOUND` on `SmallString<N>` and `SmallFlatMap<K, V, N>` (checked by
  Clang `-Werror=dangling` and `--config=clang-tidy`) prevents dangling views into inline storage
  of destroyed temporaries (issue #603 class).
- `SmallString<N>` keeps explicit NUL termination so C-string callers never read adjacent memory,
  avoiding the non-termination hazard documented in
  [0063-parse_string_finalization.md](0063-parse_string_finalization.md).
- Heap-tracking code never reads, logs, or stores allocation payload contents: only sizes, counts,
  generation IDs, and compile-time stage enum names.
- All tracking targets are strictly excluded from shipping artifacts and sanitizer lanes so
  production memory safety and ASan/UBSan coverage remain uncompromised.

## Testing and Validation

Planned and existing enforcement targets:

- **Existing ASan/UBSan allocator-exclusion list:** `//tools/ci:sanitizer_allocator_exclusions`
  (a `manual` `test_suite` referenced by `asan_exclusions` and `ubsan_exclusions` in
  `tools/ci/BUILD.bazel`). It excludes listed test binaries from ASan/UBSan; it does not audit
  transitive production or ordinary-test dependencies (TSan coverage is tracked separately in
  `build_defs/sanitizer_variants.bzl`).
- **Existing allocation regressions:** `//donner/benchmarks:svg_parse_allocation_tests`,
  `//donner/benchmarks:script_memory_tests`, `//donner/gpu:gpu_allocation_tests`, and
  `//donner/svg/renderer/benchmarks:geode_filter_allocation_tests`.
- **Existing stack-bounds unit test:** `//donner/base/tasks:worker_stack_tests` (via
  `donner/base/tasks/tests/WorkerStack_tests.cc`).
- **Existing binary-size gates:** `donner/editor/wasm/wasm_package_size_tests.py` and
  `tools/ci/native_linked_size.py`.
- **Planned (Milestone 2):** `//donner/benchmarks:memory_profile_tests` (tracker unit tests,
  histogram accuracy, stage nesting, cross-generation frees, concurrency, RSS reporting, pipeline
  stage ceilings, and steady-state re-render checks), `//donner/benchmarks:memory_profile_bench`,
  and a dependency audit confirming production libraries and ordinary unit tests have no path to
  `memory_profile_tracker`.
- **Planned (Milestone 3):** Constrained-stack pthread test targets in `//donner/benchmarks`
  covering 256 KiB / 512 KiB stacks and 100 / 1,000 / 10,000-level deep-nesting and cycle inputs,
  plus static `-Wframe-larger-than` audit integration.
- **Planned (Milestone 4):** Unit tests (including `SmallString` NUL-termination checks) and
  differential fuzzers for `SmallVector`, `SmallString`, `SmallFlatMap`, and `SmallFlatSet` in
  `//donner/base:base_tests` and `//donner/base:*_fuzzer`.

Until Milestone 2, Milestone 3, and Milestone 4 targets land, unified per-stage profiling, RSS
ceilings, transitive allocator-isolation auditing, static stack-frame ceilings, cross-subsystem
deep-nesting coverage, and `SmallString` NUL-termination enforcement are planned/diagnostic goals
rather than currently enforced CI invariants.

## Alternatives Considered

- **Extending `SvgParseAllocationTracker.h` in place for timed benchmarks:** Rejected because
  per-allocation headers and spinlocks perturb wall-clock timings, as documented in
  [0063-parse_string_finalization.md](0063-parse_string_finalization.md).
- **Linking `-Wl,--wrap=malloc` into ordinary unit tests:** Rejected because linker wraps affect
  the whole binary, conflict with sanitizers, and add atomic overhead to every allocation.
- **Adding a full runtime heap profiler (e.g., jemalloc/tcmalloc) as a default dependency:**
  Rejected because it expands build/dependency surface and conflicts with Donner Tiny size goals.
- **Unconditionally replacing all `std::vector`/`std::map` sites with inline containers:**
  Rejected because large inline buffers bloat stack frames and cold ECS components, increasing peak
  memory and binary size.

## Open Questions

- Which exact `-Wframe-larger-than` byte ceiling balances catching real stack bloat against
  legitimate parser/renderer frames without excessive allowlisting? (Determine empirically in
  Milestone 3.)
- For `AttributesComponent`, should `SmallFlatMap` keep sorted key order (binary search +
  deterministic iteration) or preserve insertion order (linear scan for small `N`)? Owning keys
  directly inside the flat map eliminates `attrNameStorage_` in either design. (Verify DOM
  serialization order contracts before converting.)
- Does `RcString`'s `std::shared_ptr<std::vector<char>>` double indirection warrant a single
  refcounted heap allocation (intrusive header + inline chars) for long strings, separate from
  `SmallString<N>`? (Measure in Milestone 2/4 before proposing.)
