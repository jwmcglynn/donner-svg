# Design: Lottie Playback, SVG `<image>` References, and Editor Import/Export

**Status:** Draft
**Author:** Not attributed
**Model:** Withheld
**Created:** 2026-12-30
**Tracking:** [#4006](https://github.com/jwmcglynn/donner/issues/4006)

## Summary

Add opt-in Lottie animation support (`.json` and `.lottie` dotLottie archives) across three layered
surfaces while keeping default and Donner Tiny builds unaffected:

1. An ECS-free base library (`//donner/lottie/...`, gated behind `//donner/lottie:lottie`, default
   `false`) providing a bounded, zero-exception RFC 8259 JSON parser, a bounded `.lottie` ZIP
   container reader, an immutable value-handle `Animation`, and a `Player` that renders directly
   through `donner::svg::RendererInterface` (TinySkia and Geode, GPU-resident with zero CPU
   readbacks).
2. SVG `<image>` Lottie references (`.json`, `.lottie`, and `data:` URIs when Lottie is enabled)
   routed through `ImageLoader` / `ResourceManagerContext`, honoring `preserveAspectRatio`,
   clipping, transforms, opacity, masks, and filters, synchronized with the document clock
   (`SVGDocument::setTime()`, `components::AnimationSystem::nextAnimationFrameTime(Registry&)`).
3. Editor-only Lottie integration (`//donner/editor/...`): importing `.json` / `.lottie` files with
   live playback and scrubbing, DOM-first conversion to editable Donner SVG, and SVG (static plus
   SMIL animation) export to Lottie JSON.

## Goals

- Keep `//donner/lottie:lottie` opt-in (default `false`) so default and Donner Tiny binary-size
  budgets remain unchanged.
- Expose a clean public value-handle API (`Animation`, `Player`, `LottieLimits`, `LottieError`)
  with zero ECS leakage, no C++ exceptions, no `std::any`, and no Rust dependencies.
- Enforce strict resource limits on all untrusted JSON, `.lottie` ZIP, geometry, and per-frame draw
  inputs, backed by unit tests and libFuzzer targets.
- Render Lottie frames directly as vector commands through `RendererInterface` on both TinySkia
  and Geode, keeping GPU rendering resident with zero CPU readbacks during ordinary playback.
- Integrate SVG `<image>` Lottie references with the existing `ResourceLoaderInterface` sandbox,
  `DocumentResourceFamilyBudget`, `ProcessingMode::SecureStatic`, and `DirtyFlagsComponent::ContentFrame`
  invalidation without reparsing, restyling, or rebuilding the render tree on frame changes.
- Provide DOM-first Lottie-to-SVG conversion and editor-only SVG-to-Lottie JSON export with
  round-trip tests.

## Non-Goals

- Lottie export inside the base `//donner/lottie` library (export lives strictly in
  `//donner/editor/...`).
- After Effects JavaScript expressions (`ef` / expression evaluation engines). Executing arbitrary
  expression scripts is excluded for security, determinism, and binary-size reasons.
- 3D camera/light layers or rasterized CPU fallback rendering for Geode.
- Automatic enablement in Donner Tiny or default BCR builds without opting into
  `//donner/lottie:lottie`.
- Network fetching inside `//donner/lottie`; external asset loading flows exclusively through the
  host's `ResourceLoaderInterface`.

## Next Steps

- Complete PR 1 (`//donner/lottie/...` design doc, bounded JSON and `.lottie` parsers, immutable
  `Animation`, `Player`, TinySkia and Geode rendering tests, and structured fuzzer).
- Follow sequentially in stacked PRs for keyframe/mask/matte/precomp evaluation, SVG `<image>`
  integration, editor import/playback/conversion, and editor SVG-to-Lottie export.

## Implementation Plan

- [x] PR 1: Design doc, core bounded parsers, fuzzer, and base player/rendering (`//donner/lottie/...`)
  - [x] Add `docs/design_docs/0081-lottie.md`, index entry, and Doxygen navigation link.
  - [x] Implement iterative, bounded, exception-free RFC 8259 JSON parser (`JsonParser`).
  - [x] Implement bounded `.lottie` ZIP reader (`DotLottie`) reusing `zlib` with EOCD, CRC-32,
        compression-ratio, entry-count, and path-traversal checks.
  - [x] Implement public value-handle `Animation`, `Player`, `LottieLimits`, and `LottieError` with
        zero ECS headers in the public API.
  - [x] Render solid layers, null parent transforms, shape layers (groups, rect, ellipse, polystar,
        Bézier paths, solid fill, solid stroke with dashes, group transforms, opacity, `ip`/`op`).
  - [x] Add unit tests, TinySkia and Geode pixel tests via `bitmap_golden_compare`, readback-zero
        assertions on Geode, API/dependency boundary audits, and structured libFuzzer target.
- [ ] PR 2: Animation, keyframes, masks, track mattes, precomps, gradients, trim paths, and blend modes
  - [ ] Evaluate scalar/vector/color/shape keyframes (linear, hold, cubic Bézier easing, spatial
        Bézier tangents) and split-position (`x`/`y`) keyframes.
  - [ ] Support masks (add, subtract, intersect, inverted), track mattes (alpha, alpha inverted,
        luma, luma inverted), precomp layers (`ty = 0`) with time remapping/stretching and cycle
        guarding, gradient fills/strokes (`gf`/`gs`), trim paths (`tm`), repeaters (`rp`), blend
        modes (`bm`), and embedded image assets (`ty = 2`).
- [ ] PR 3: SVG `<image>` Lottie references and timeline integration
  - [ ] Gate integration behind `//donner/lottie:lottie_enabled` with zero overhead when disabled.
  - [ ] Recognize `.json`, `.lottie`, and matching `data:` URIs in `ImageLoader` and
        `ResourceManagerContext`, reserving retained bytes in `DocumentResourceFamilyBudget`.
  - [ ] Render `LoadedLottieImageComponent` via `RendererDriver` with `preserveAspectRatio`,
        clipping, transforms, opacity, masks, and filters on TinySkia and Geode (zero readbacks).
  - [ ] Synchronize document time via `SVGDocument::setTime()`, `RestartAnimatedImages()`, and
        `components::AnimationSystem::nextAnimationFrameTime(Registry&)`, marking only
        `DirtyFlagsComponent::ContentFrame` on time advances and holding frame 0 in
        `ProcessingMode::SecureStatic` and static sub-documents.
- [ ] PR 4: Editor Lottie import, live playback/scrubbing, and DOM-first SVG conversion
  - [ ] Add File menu / drag-open Lottie import in `//donner/editor/...` with live preview playback
        and timeline scrubbing using the editor preview clock.
  - [ ] Implement DOM-first Lottie-to-SVG conversion creating editable `SVGDocument` elements and
        attributes (never raw string surgery).
- [ ] PR 5: Editor SVG-to-Lottie export and round-trip tests
  - [ ] Implement editor-only `LottieExporter` covering static vector geometry, paints, gradients,
        transforms, opacity, clips, and SMIL `<animate>` / `<animateTransform>` keyframes.
  - [ ] Add round-trip tests validating exported Lottie JSON through `Animation::FromJson` and
        comparing rendered frames on TinySkia and Geode.

## Proposed Architecture

```mermaid
flowchart LR
  Input["Untrusted bytes (.json / .lottie)"] --> Container["DotLottie ZIP Reader (zlib)"]
  Input --> Json["Bounded RFC 8259 JsonParser"]
  Container --> Json
  Json --> LottieParser["LottieParser (limits + schema validation)"]
  LottieParser --> Animation["lottie::Animation (immutable value handle)"]
  Animation --> Player["lottie::Player (clock + frame state)"]
  Player --> RHI["svg::RendererInterface (TinySkia / Geode)"]
  Animation -. "PR 3: <image>" .-> ResourceMgr["ResourceManagerContext / RendererDriver"]
  Animation -. "PR 4: editor" .-> SvgConvert["DOM-first Lottie -> SVGDocument"]
  SvgDoc["SVGDocument (static + SMIL)"] -. "PR 5: editor" .-> Exporter["Editor LottieExporter -> JSON"]
```

### Layering and Build Configuration

- `//donner/lottie:lottie` is a `bool_flag` defaulting to `False` with `config_setting`
  `//donner/lottie:lottie_enabled`.
- `//donner/lottie:json_parser` and `//donner/lottie:dot_lottie` depend only on `//donner/base`
  and `@zlib` (for raw DEFLATE inflate and CRC-32).
- `//donner/lottie:lottie_core` holds the immutable `AnimationData`, `Animation`, `Player`, parser,
  and `RendererInterface` emitter. Public headers forward-declare `svg::RendererInterface` and
  `svg::PreserveAspectRatio` and never include `entt`, `Registry`, `Entity`, or `SVG*` facade
  headers.
- `//donner/svg` does not depend on `//donner/lottie` unless `lottie_enabled` is true (starting in
  PR 3). Donner Tiny and default builds link zero Lottie translation units.
- Lottie-to-SVG conversion and SVG-to-Lottie JSON export live strictly in `//donner/editor/...` so
  export logic never inflates runtime library binaries.

### Rendering Strategy

- Every frame renders directly through `RendererInterface` (`pushClip`, `pushTransform`,
  `pushIsolatedLayer`, `pushMask`, `setPaint`, `drawPath`, `drawImage`) using `destFromSource`
  transform naming throughout.
- Layers and shape group items render back-to-front (reverse of Lottie array order, where index 0 is
  frontmost).
- Parent transform chains detect cycles and enforce depth limits before composing transforms.
- Ordinary playback on Geode keeps all geometry and composition GPU-resident with zero CPU
  readbacks.

## API / Interfaces

```cpp
namespace donner::lottie {

struct LottieLimits { /* byte, container, JSON, geometry, nesting, and draw caps */ };
struct LottieError { enum class Code : uint8_t { ... }; std::string message; std::size_t offset; };

class Animation {
public:
  static std::variant<Animation, LottieError> FromJson(std::span<const std::uint8_t> bytes,
                                                       const LottieLimits& limits = {});
  static std::variant<Animation, LottieError> FromDotLottie(std::span<const std::uint8_t> bytes,
                                                            std::string_view animationId = {},
                                                            const LottieLimits& limits = {});
  static std::variant<Animation, LottieError> FromBytes(std::span<const std::uint8_t> bytes,
                                                        const LottieLimits& limits = {});

  Vector2d size() const;
  double width() const;
  double height() const;
  double frameRate() const;
  double inPoint() const;
  double outPoint() const;
  double durationSeconds() const;
  RcString name() const;
  RcString version() const;
  std::size_t layerCount() const;
  std::size_t assetCount() const;
  std::size_t retainedBytes() const;
  static bool LooksLikeDotLottie(std::span<const std::uint8_t> bytes);
  static bool LooksLikeLottieJson(std::span<const std::uint8_t> bytes);
};

class Player {
public:
  explicit Player(Animation animation);
  Animation animation() const;
  void setTimeSeconds(double seconds);
  double timeSeconds() const;
  void setFrame(double frame);
  double currentFrame() const;
  void setLoop(bool loop);
  bool loop() const;
  void setSpeed(double speed);
  double speed() const;
  double frameAtTime(double seconds) const;
  double durationSeconds() const;
  bool isFinishedAt(double seconds) const;
  std::optional<double> nextFrameTime(double currentSeconds) const;
  bool render(svg::RendererInterface& renderer, const Box2d& targetRect) const;
  bool render(svg::RendererInterface& renderer, const Box2d& targetRect,
              const svg::PreserveAspectRatio& preserveAspectRatio) const;
};

}  // namespace donner::lottie
```

## Security / Privacy

### Trust Boundaries and Threat Model

All Lottie JSON bytes, `.lottie` ZIP archives, embedded base64/asset payloads, and SVG `<image>`
references are untrusted input. Key threats are stack overflow from deeply nested JSON or parent
chains, zip bombs / path traversal in `.lottie` archives, CPU/memory exhaustion from huge vertex
counts, extreme layer/precomp fan-out, non-finite floating-point coordinates, and unintended
external fetches in `ProcessingMode::SecureStatic`.

### Defensive Limits

All limits live in `LottieLimits` with conservative defaults:

- Input size: 16 MiB encoded bytes; `.lottie` archive 16 MiB compressed, 64 entries max, 1 MiB
  max `manifest.json`, 32 MiB max single-entry and total uncompressed, 100x compression-ratio cap
  (with a 64 KiB floor for small JSON files), CRC-32 verification, local-header cross-checking,
  strict rejection of encrypted, ZIP64, multi-disk, trailing compressed bytes, and unsupported
  compression methods, and path-traversal rejection (`/`, `\`, `..`, NUL, duplicates).
- JSON parser: iterative (zero call-stack recursion), 64 max nesting depth, 200,000 max nodes,
  4 MiB max single string, 16 MiB max total string bytes, 8,192 max object members, 65,536 max
  array elements, strict UTF-8 and surrogate-pair validation, finite IEEE-754 numbers only
  (with underflow to `0.0` per RFC 8259).
- Composition and geometry: `1e-6` to `16,384` px canvas dimensions, 1,024 max total layers
  (root plus precomp assets), 256 max assets, 1,024 max shapes per layer, 16,384 max total shapes,
  64 max dash entries per stroke, 8,192 max vertices per shape, 131,072 max total vertices, 4,096
  max keyframes per property, 32 max group nesting depth, 16 max precomp depth (enforced when PR 2
  expands precomp layers), 8,192 max draw calls per frame, 600 s max duration, O(L) iterative
  parent-cycle rejection, checked 32-bit integer conversions, and finite transforms and coordinates.
- No C++ exceptions, no `std::any`, no expression script evaluation, and no Rust dependencies.

### Enforced Invariants and CI Targets

- Iterative JSON parser depth/node/UTF-8 limits and malformed-input rejection:
  `//donner/lottie:json_parser_tests`.
- `.lottie` EOCD, CRC-32, compression ratio, path traversal, and entry caps:
  `//donner/lottie:dot_lottie_tests`.
- Cyclic parent-layer handling, geometry/layer/draw caps, value-handle rendering on TinySkia and
  Geode, and zero GPU readbacks during Geode rendering:
  `//donner/lottie:lottie_tests` and `//donner/lottie:lottie_tests_geode`.
- Public API boundary (no `//donner/svg:svg*` or `//donner/script` dependency) and zero Rust
  dependencies: `//donner/lottie:lottie_public_api_audit_test` and
  `//donner/lottie:lottie_no_rust_dependency_audit_test`.
- Arbitrary malformed/adversarial inputs across `FromJson`, `FromDotLottie`, `FromBytes`, and
  bounded `Player::render`: `//donner/lottie:lottie_structured_fuzzer` (corpus replay in PR CI and
  `lottie_structured_fuzzer_soak` via `fuzz-lane //...` in nightly Fuzz).

## Testing and Validation

- Unit tests cover JSON parsing, `.lottie` ZIP extraction (archives synthesized in-memory via zlib),
  Lottie schema parsing, resource limits, transform parent cycles, and animation clock semantics.
- Pixel tests compare `Player::render` output against independently constructed expected bitmaps
  using `CompareBitmapToBitmap` from `donner/editor/tests:bitmap_golden_compare` on both TinySkia
  and Geode, asserting zero `RendererReadbackStats::count` on Geode during ordinary rendering.
- Structured libFuzzer harness exercises JSON parsing, `.lottie` extraction, and frame rendering
  under tight limits to guarantee no crashes, hangs, or unbounded allocations.
- Every PR runs targeted affected tests, `tools/ci/lint_lane.sh`, and
  `python3 tools/cmake/gen_cmakelists.py --check`.

## Dependencies

- `//donner/base` (geometry, `PathBuilder`, `Transform2d`, `RcString`, `Box2d`).
- `@zlib` (already a root `bazel_dep` in `MODULE.bazel`) for raw DEFLATE inflate and CRC-32.
- `//donner/svg/renderer:renderer_interface` for vector draw submission (implementation side; public
  headers only forward-declare `svg::RendererInterface` and `svg::PreserveAspectRatio`).
- No new external dependencies are added. `nlohmann_json` remains `dev_dependency = True`.

## Open Questions

- Should `//donner/lottie:lottie` also be exposed through `donner.configure(lottie = ...)` in
  `config/extensions.bzl` once PR 3 wires `<image>` support?
- For `.lottie` v2 archives with multiple animations and themes, PR 2 defines whether theme slot
  overrides are in scope or deferred.
