# Design: Editor-Only Adobe Photoshop (.psd) Import

**Status:** Implemented
**Author:** jwmcglynn
**Model:** Withheld
**Created:** 2026-12-30

## Summary

Adds an editor-only Adobe Photoshop (`.psd`) importer under `//donner/editor/psd_import` that converts untrusted `.psd` byte streams directly into editable Donner SVG documents. The importer preserves vector masks, shape layers, gradients, strokes, layer groups, clipping masks, blend modes, opacities, basic text, and compatible layer effects (`lfx2`/`lmfx` lowered to SVG `<filter>` primitives), and embeds raster pixel layers cleanly as bounded PNG data URIs. File -> Open / Import in the native and browser editors and native drag-and-drop route through `EditorImportDispatch`. Core engine packages (`//donner/base`, `//donner/svg`) and Donner Tiny builds remain untouched. Tracked in issue #4008.

## Goals

- Keep all `.psd` parsing and conversion strictly inside `//donner/editor/psd_import` with zero additions to `//donner/base` or Donner Tiny.
- Produce standard, editable, XML-escaped SVG documents that round-trip cleanly through `donner::xml::XMLParser` and `donner::svg::parser::SVGParser` without a proprietary intermediate format.
- Support PSD version 1 headers, Color Mode Data, 8BIM Image Resources (`2000-2997` paths, resolution info, ICC presence warning), and Layer and Mask Information with Raw, PackBits RLE, ZIP, and ZIP-with-prediction channel decoders.
- Convert RGB, Grayscale, and CMYK (8-bit and 16-bit) channels to sRGB, and read the layers of 16-bit files from their `Lr16` block. A 16-bit file whose layers cannot be read, or would make too large an SVG, still opens as one flat picture, with a warning, if that picture is small enough to embed.
- Convert layer hierarchy (`lsct`/`lsdk`), Unicode layer names (`luni`), visibility, opacity, fill opacity (`iOpa`), CSS `mix-blend-mode`, clipping masks (`<clipPath>` / alpha `<mask>`), vector masks (`vmsk`/`vsms`), solid color (`SoCo`), gradient fills (`GdFl`), vector originating primitives (`vogk`), vector strokes (`vstk`), raster layers (`<image>`), and basic text (`TySh`).
- Lower compatible layer effects (`lfx2`/`lmfx`) to SVG `<filter>` primitives: Drop Shadow (`DrSh`), Outer Glow (`OrGl`), Inner Shadow (`IrSh`), Inner Glow (`IrGl`), Color Overlay (`SoFi`), Gradient Overlay (`GrFl`), and Stroke (`FrFX`), emitting non-fatal warnings for unsupported effects.
- Enforce strict untrusted-input resource limits, zero C++ exceptions, no `std::any`, no Rust dependencies, and structured libFuzzer coverage.
- Wire File -> Open / Import and drag-and-drop through a shared editor dispatch hook without adopting the source `.psd` file handle for Save.

## Non-Goals

- Adding `.psd` parsing or dependencies to `//donner/base`, `//donner/svg`, or Donner Tiny.
- Writing or exporting `.psd` files.
- Full Photoshop rendering parity for unsupported features such as adjustment layers, smart objects, 3D layers, layer comps, ICC color management transforms, Bevel and Emboss, Satin, or Pattern Overlay.
- PSB (large document version 2), Bitmap, Indexed, Duotone, Multichannel, Lab, or 1-bit/32-bit float image modes.
- Running arbitrary scripts, external file fetches, or system font loading during import.
- Adopting imported `.psd` paths as the editor Save target (Save must never overwrite the source `.psd` with SVG).

## Next Steps

- Decide the open questions below when users ask for color profiles or for global paths.

## Implementation Plan

- [x] Milestone 1: Bounded `.psd` parser, core SVG converter, tests, and fuzzer
  - [x] Add `//donner/editor/psd_import` package with `PsdImporter.h` public API and strict `PsdImportLimits`.
  - [x] Implement bounds-checked big-endian reader (`PsdReader`) with UTF-16BE to UTF-8 decoding and XML-safe escaping.
  - [x] Implement bounded Action Descriptor parser (`PsdDescriptor`) for `SoCo`, `GdFl`, `vstk`, `vogk`, color descriptors, and basic `TySh` text extraction.
  - [x] Implement 8BIM path / `vmsk` / `vsms` Bezier parser (`PsdPath`) and SVG `<path>` emitter.
  - [x] Implement Raw, PackBits RLE, ZIP, and ZIP-prediction channel decoders, RGB/Grayscale/CMYK (8/16-bit) to sRGB conversion, and minimal zlib-backed RGBA8 PNG encoder (`PsdCompression`).
  - [x] Implement PSD document parser (`PsdParser`) covering header, Color Mode Data, Image Resources, Layer and Mask Information, and flattened fallback Image Data.
  - [x] Implement SVG emitter (`PsdSvgConverter`) reconstructing groups, clipping masks, vector masks, shapes, gradients, strokes, raster layers, basic text, and non-fatal diagnostics.
  - [x] Add synthetic unit tests and structured libFuzzer target (`psd_import_fuzzer`) with seed corpus.
- [x] Milestone 2: Compatible layer effects, raster/text polish, and editor UI integration
  - [x] Parse `lfx2` and `lmfx` layer effects descriptors with strict depth/item/effect caps (`PsdEffects`).
  - [x] Lower `DrSh`, `OrGl`, `IrSh`, `IrGl`, `SoFi`, `GrFl`, and `FrFX` to Donner-compatible SVG `<filter>` primitives.
  - [x] Emit explicit non-fatal warnings for unsupported Photoshop-only effects while preserving layer geometry.
  - [x] Wire native File -> Open / Import and drag-and-drop via `EditorImportDispatch` (shared extension + magic-byte dispatch coordinated with #4005 and #4006) without adopting the source `.psd` path as the Save target.
  - [x] Wire browser binary `arrayBuffer()` picker transport for `.psd` without adopting the source file handle.

## Proposed Architecture

```mermaid
flowchart LR
  Input["Untrusted .psd bytes"] --> Reader["PsdReader (bounds-checked BE reader)"]
  Reader --> Parser["PsdParser (header, resources, layers, channels)"]
  Parser --> Desc["PsdDescriptor (Action Descriptors, colors, SoCo/GdFl/vstk/vogk/TySh)"]
  Parser --> Path["PsdPath (8BIM 2000-2997 & vmsk/vsms)"]
  Parser --> Comp["PsdCompression (Raw/PackBits/ZIP/Pred, CMYK/Gray/RGB, PNG)"]
  Desc --> Conv["PsdSvgConverter (layer tree, clipPath/mask, SVG XML escaping)"]
  Path --> Conv
  Comp --> Conv
  Conv --> Out["PsdImportResult { svg, width, height, warnings }"]
  Out --> DOM["Donner XMLParser / SVGParser -> Editable SVG DOM"]
```

All code lives inside `//donner/editor/psd_import` with visibility restricted to `//donner/editor:__subpackages__`. Existing dependencies are reused directly:

- `//donner/base` (`Expected`, `RcString`, `StringUtils`, `Utils`, `FormatNumberForSVG`)
- `//donner/base/encoding:base64` (data URI encoding for embedded PNG layers)
- `//donner/base/encoding:decompress` (exact-size bounded zlib inflation)
- `//donner/base/parser` (`NumberParser` for locale-independent EngineData number parsing)
- `//donner/base/xml` (`EscapeAttributeValue`, `EscapeTextContent`)
- `//third_party:zlib` (minimal deterministic PNG `IDAT` compression)

Layer reconstruction walks PSD records bottom-to-top to match SVG painter's order. `lsct`/`lsdk` section dividers form a bounded group stack (`3` opens a group frame, `1`/`2` closes it with the group's metadata). Adjacent layers with `clipping == 1` are grouped under a `<clipPath>` (vector base) or alpha `<mask mask-type="alpha">` (raster base). Vector shape layers prefer exact `<rect>`/`<ellipse>` elements from valid `vogk` metadata and fall back to `<path>` from `vmsk`/`vsms`.

Non-normal PSD blend modes map to CSS `style="mix-blend-mode: ..."` (never presentation attributes, because `mix-blend-mode` is CSS-only in Donner). Layer names prefer `luni` UTF-16BE over the 4-byte-padded Pascal name, preserving the original string in `data-name` and emitting a unique sanitized XML `id`.

## API / Interfaces

```cpp
struct PsdImportResult {
  std::string svg;
  uint32_t width = 0;
  uint32_t height = 0;
  std::vector<PsdImportWarning> warnings;
};

struct PsdImportOptions {
  PsdImportLimits limits;
  bool embedRasterLayers = true;
  bool importTextLayers = true;
  bool importGlobalPathsAsHidden = false;
};

PsdImportLimits BrowserPsdImportLimits();
bool IsPsdData(std::span<const uint8_t> bytes);
Expected<PsdImportResult, PsdImportError> ImportPsdToSvg(
    std::span<const uint8_t> bytes, const PsdImportOptions& options = {});
```

The API takes raw bytes and returns either an `Expected` SVG string with dimensions and non-fatal warnings or a structured error code, byte offset, and diagnostic message. No file system access, global mutable state, exceptions, or `std::any` are used.

## Error Handling

All structural, bounds, version, color-mode, bit-depth, compression, and resource-limit failures return `Unexpected<PsdImportError>` cleanly without crashing or partially returning truncated SVG. The one exception is the `Lr16` block of a 16-bit file: if its layers cannot be read, or if their SVG would be too large, the import uses the flat picture and adds a warning. Without a flat picture of at most `maxRasterEmbedPixels` (4 megapixels), it returns the error of the layers. The format has no encryption of its own; a file encrypted by another program fails the signature check. Recoverable feature gaps (unsupported blend modes, adjustment layers, unsupported layer effects, ICC profiles, approximate text metrics, unbalanced section dividers, invalid XML control characters sanitized with replacement) record structured `PsdImportWarning` entries bounded by `limits.maxWarnings`.

## Security / Privacy

- **Trust boundary:** Every byte of the `.psd` input is untrusted and hostile. Input is processed purely in memory with no file I/O, network fetches, shell execution, or dynamic code loading.
- **Resource limits:** `PsdImportLimits` caps input size (64 MiB), canvas and layer dimensions (8192 px per side, 16M pixels), layer count (512), channels per layer (16), group nesting depth (32), Color Mode Data (1 MiB), Image Resources (16 MiB, 1024 blocks), Layer and Mask section (64 MiB), Additional Layer Info blocks (64 per layer, 128 global), Action Descriptor nesting depth (16), item counts (1024 per descriptor, 8192 total), raw descriptor blobs (256 KiB per field, 1 MiB total), string length (64 KiB), path records/subpaths/knots (4096/512/4096), gradient stops (64), layer effects per layer (32), filter primitives per layer (32), decompressed channel bytes (64 MiB) and aggregate decompressed bytes (128 MiB), RGBA bytes that all layers keep in memory (256 MiB), compression expansion ratio (1032x, the most that deflate can reach, with small-stream slack), embedded raster pixels/bytes (4M pixels per layer, 32 MiB encoded total), output SVG bytes (48 MiB; the native editor accepts 16 MiB), and warning count (256). `BrowserPsdImportLimits` lowers the RGBA bytes to 64 MiB and the output SVG to 8 MiB, because the browser editor has a fixed WebAssembly heap of 384 MiB and saves at most 8 MiB.
- **Integer overflow and UB safety:** Every multi-byte read uses explicit big-endian shifts; dimension products, rectangle extents, relative mask origins, offsets, and buffer reservations use overflow-checked or 64-bit arithmetic before allocation; SVG and path numbers format through `donner::detail::FormatNumberForSVG` and EngineData numbers parse through `donner::parser::NumberParser` (locale-independent, no fixed `snprintf` stack buffers).
- **XML injection prevention:** All strings placed in SVG attributes or text nodes pass through `donner::xml::EscapeAttributeValue` or `donner::xml::EscapeTextContent`; identifiers are restricted to safe ASCII XML ID characters. No hand-rolled XML scanning exists in the importer.
- **Dependency and language invariants:** Enforced by `tools/ci/lint_lane.sh` (banned patterns, formatting, no-Rust verifier, fuzzer coverage) and `//donner/editor/psd_import:psd_import_tests`.
- **Save-path safety:** An imported `.psd` never becomes the Save target, so Save cannot replace it with SVG text. Enforced by `//donner/editor/tests:editor_import_dispatch_tests` and `//donner/editor/wasm/tests:browser_file_dialogs_test`.
- **Fuzzing invariant:** `//donner/editor/psd_import:psd_import_fuzzer` exercises header, resources, descriptor nesting, path decoding, RLE/ZIP/ZIP-prediction decompression, and SVG conversion under reduced fuzzing resource limits. Every fuzz target is soaked automatically by `.github/workflows/fuzz.yml`, verified by `tools/ci/fuzz_lane_coverage.py`.

## Testing and Validation

- `//donner/editor/psd_import:psd_import_tests`: synthetic, in-memory constructed `.psd` fixtures (zero real or private `.psd` files) covering:
  - Header validation, PSB version 2 rejection, unsupported color modes and bit depths, truncated sections, and resource-limit rejection (oversized dimensions, layer counts, descriptor depth, expansion ratio, output cap).
  - Layers of 16-bit files in the global `Lr16` block, the flat picture when they cannot be read or are too large, and the memory limit of the browser editor.
  - Raw, PackBits RLE, ZIP, and ZIP-with-prediction decoding (8-bit and 16-bit), RGB/Grayscale/CMYK to sRGB conversion, and flattened-image fallback.
  - Layer tree groups (`lsct`/`lsdk`), `luni` Unicode names, visibility, opacity, fill opacity, CSS `mix-blend-mode` mapping, clipping masks (`<clipPath>` and alpha `<mask>`), and XML escaping of hostile names.
  - Vector masks (`vmsk`/`vsms`), 8BIM path records (`2000-2997`), cubic Beziers, `SoCo` fills, `GdFl` linear and radial gradients (including interior `Trns` stops), `vogk` rects/rounded-rects/ellipses (with multi-shape and asymmetric-radius fallback to `vmsk`), `vstk` strokes with cap/join/dash (`#Nne` width-multiplied), embedded PNG `<image>` verification (8-byte signature, `IHDR`, CRC32, `IDAT` zlib round-trip, `IEND`), and `TySh` basic text extraction.
  - Full SVG round-trip verification through `donner::xml::XMLParser::Parse` and `donner::svg::parser::SVGParser::ParseSVG`.
- `//donner/editor/psd_import:psd_import_fuzzer`: deterministic corpus replay with synthetic `.psd` seeds (`flat_rgb_2x2.psd`, `flat_gray_rle_4x1.psd`, `flat_cmyk_2x2.psd`, `shape_layer.psd`, `zip_pred_gray_4x2.psd`, `lr16_gray_1x1.psd`) and soak coverage via `.github/workflows/fuzz.yml`.
- `//donner/editor/tests:editor_import_dispatch_tests`: format detection, the error for `.psb` files, and Save targets.
- `//donner/editor/wasm/tests:browser_file_dialogs_test`: the formats that the browser picker offers, binary reads, the 8 MiB limit, and Save handles.
- Repo checks: `tools/format/clang_format.sh -i`, `tools/lint.sh`, `python3 tools/check_design_doc_index.py`, `python3 tools/check_design_doc_provenance.py`, `python3 tools/cmake/gen_cmakelists.py --check`.

## Alternatives Considered

- **External PSD parsing library:** Rejected to avoid introducing new third-party supply-chain risk, C++ exceptions, or licensing surface when Donner already provides zlib, base64, and XML escaping.
- **Core engine integration (`//donner/svg` or `//donner/base`):** Rejected because `.psd` is an authoring import format, not a runtime SVG feature, and must not bloat Donner Tiny or browser viewer builds.
- **Raster-only composite import:** Rejected because artists import `.psd` files specifically to keep editable vector shapes, masks, gradients, groups, and layer hierarchy.

## Open Questions

- Should optional future work map `1039` embedded ICC profiles via a bounded color-transform library, or remain device-to-sRGB with an explicit warning?
- Should global 8BIM paths (`2000-2997`) remain opt-in via `importGlobalPathsAsHidden` or surface in an editor import options prompt?
