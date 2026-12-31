# Design: Editor-Only Adobe Illustrator (.ai) Import

**Status:** In Progress. Tracking issue [#4005](https://github.com/jwmcglynn/donner/issues/4005)
covers editor-only import of PDF-compatible `.ai` files into editable SVG documents. Milestone 1
([#4017](https://github.com/jwmcglynn/donner-svg/pull/4017)) is merged; Milestone 2 (layers,
shadings, clipping, blend modes, text, embedded rasters, and native/browser editor UI wiring) is
implemented under `donner/editor/` and awaiting review and CI completion.
**Author:** Donner Contributors
**Model:** Not recorded
**Created:** 2026-12-30

## Summary

Modern Adobe Illustrator (`.ai`) files saved with PDF compatibility embed a standard PDF stream
representing the artwork. This design adds an editor-only importer under `//donner/editor/ai_import`
that converts that PDF subset directly into editable SVG documents (serialized through Donner's
XML writer and loaded into the normal DOM-backed editor workflow). No proprietary intermediate
format is introduced, and core libraries (`//donner/base`, `//donner/svg`, and Donner Tiny builds)
gain zero new dependencies or code size.

## Goals

- Import modern PDF-compatible `.ai` files into editable, well-formed SVG documents inside
  `//donner/editor/ai_import`.
- Support PDF classic xref tables, xref streams (`/Type /XRef`), hybrid `/XRefStm` trailers, and
  object streams (`/Type /ObjStm`).
- Support `FlateDecode` (bounded streaming inflate via existing `//third_party:zlib` plus PNG and
  TIFF predictors), `ASCII85Decode`, `ASCIIHexDecode`, and `LZWDecode`.
- Convert vector paths and transforms (`m`, `l`, `c`, `v`, `y`, `h`, `re`, `q`, `Q`, `cm`), paint
  operators (`S`, `s`, `f`, `F`, `f*`, `B`, `B*`, `b`, `b*`, `n`), fill rule, stroke cap/join/dash
  and miter limit, `DeviceRGB`/`DeviceCMYK`/`DeviceGray`/`Separation`/`DeviceN`/`ICCBased`/
  `Indexed`/`CalGray`/`CalRGB` colors, and `CropBox`/`MediaBox` artboards mapped to SVG `viewBox`.
- Support Optional Content Groups (`/OC`), axial and radial shadings (`/Shading` Types 2 and 3),
  clipping paths (`W`/`W*`), opacity and blend modes (`/ExtGState`), basic text (`BT`/`ET`, `Tf`,
  `Tm`, `Td`/`TD`/`T*`, `Tj`/`TJ`/`'`/`"`), and embedded raster XObjects (`/Subtype /Image`).
- Fail cleanly with clear, actionable errors on legacy pre-PDF PostScript `.ai` files and
  encrypted PDFs (`/Encrypt`).
- Keep zero C++ exceptions, no `std::any`, no Rust dependencies, and no hand-rolled XML scanning.

## Non-Goals

- Adding `.ai` or PDF support to `//donner/base`, `//donner/svg`, or Donner Tiny builds.
- Supporting legacy pre-PDF PostScript `.ai` files (versions prior to Illustrator 9 / un-compatible
  EPS/PostScript saves).
- Decrypting password-protected or DRM-protected PDFs.
- Round-tripping Illustrator-proprietary private data blobs (`%AI*` comments or private piece
  info).
- Full PDF typesetting, interactive PDF forms, annotations, multimedia, or 3D objects.

## Next Steps

- Complete final review, CI verification, and merge of Milestone 2 under `//donner/editor/...`
  (layers, axial/radial gradients, clipping paths, opacity/blend modes, basic text, embedded
  rasters, and native/browser editor UI wiring).
- Consider follow-up fidelity improvements beyond Milestone 2 (for example `/SMask`/`/Mask`
  compositing, Type 3/text-clipping modes, and richer PDF font metrics).

## Implementation Plan

Tracked by [#4005](https://github.com/jwmcglynn/donner/issues/4005).

- [x] Milestone 1: Core PDF parser and vector-to-SVG converter ([#4017](https://github.com/jwmcglynn/donner-svg/pull/4017))
  - [x] Bounded resource limits and error model (`AiImportLimits.h`)
  - [x] Stream filters (`FlateDecode` with predictors, `ASCII85Decode`, `ASCIIHexDecode`,
        `LZWDecode`)
  - [x] PDF tokenizer, classic xref, xref streams, hybrid `/XRefStm`, object streams, legacy
        PostScript and `/Encrypt` rejection
  - [x] Color conversion (`DeviceGray`, `DeviceRGB`, `DeviceCMYK`, `Separation`, `DeviceN`,
        `ICCBased`, `CalGray`, `CalRGB`, `Indexed`) with bounded tint-function evaluation
  - [x] Content-stream path, CTM stack, Form XObject, and stroke/fill conversion to `XMLDocument`
  - [x] Unit tests with synthetic PDF/.ai fixtures and structured libFuzzer target
        (`//donner/editor/ai_import:ai_import_tests`,
        `//donner/editor/ai_import:ai_import_structured_fuzzer`, and
        `//donner/editor/ai_import:ai_import_structured_fuzzer_soak`)
- [x] Milestone 2: Rich constructs and editor UI wiring
  - [x] Optional Content Groups (`/OC`) mapped to named `<g>` layers
  - [x] Axial and radial shadings (`/Shading` Types 2 and 3) mapped to SVG gradients
  - [x] Clipping paths (`W`, `W*`) mapped to `<clipPath>`
  - [x] Opacity and blend modes (`/ExtGState` `/ca`, `/CA`, `/BM`)
  - [x] Basic text extraction with standard encodings and `ToUnicode` CMap decoding
  - [x] Embedded raster XObjects (`/Subtype /Image`) as bounded data URIs
  - [x] Editor UI wiring (`File -> Open / Import .ai`, browser picker, and drag-and-drop)

## Proposed Architecture

```mermaid
flowchart LR
  Input["Untrusted .ai bytes"] --> Detect["Header & /Encrypt check"]
  Detect --> PdfDoc["PdfDocument (xref, XRefStm, ObjStm)"]
  PdfDoc --> Filters["PdfStreamFilters (Flate, LZW, ASCII85, ASCIIHex, Predictor)"]
  Filters --> Conv["AiToSvgConverter (CTM, paths, colors, Form XObjects)"]
  Conv --> Xml["XMLDocument + WriteXmlDocument"]
  Xml --> Editor["EditorApp DOM load"]
```

All code lives inside `//donner/editor/ai_import` with visibility restricted to `//donner/editor/...`
so core SVG and Donner Tiny targets never link it. Output SVG is constructed as an
`donner::xml::XMLDocument` tree and serialized via `donner::xml::WriteXmlDocument`, guaranteeing
well-formed XML 1.0 escaping without hand-rolled XML string scanning or markup concatenation.

PDF user space places the origin at the lower-left corner with Y increasing upward; SVG places the
origin at the upper-left corner with Y increasing downward. The initial `svgFromUser` matrix maps
the active page's `CropBox` (intersected with `MediaBox` when present) to `[0, 0, width, height]`
and applies `/Rotate` when present. Axis-aligned translations and uniform scales transform path
coordinates directly for clean, editable SVG output; rotated, sheared, or anisotropically scaled
paths emit an explicit `transform="matrix(...)"` attribute so stroke geometry stays exact.

## Security / Privacy

- **Untrusted input boundary:** Every `.ai` file is treated as hostile input.
- **Explicit resource limits:** `AiImportLimits` enforces caps on input size (32 MiB), object and
  xref entry counts (200,000), xref `/Prev` chain depth (32), total objects loaded across
  `/ObjStm` streams (200,000), dictionary entries (4,096), array elements (65,536),
  container/graphics-state/Form XObject nesting depth (64), compressed stream size (32 MiB),
  per-stream decoded bytes (64 MiB), aggregate decoded bytes charged per filter stage across the
  document (128 MiB), Flate/LZW/filter-chain expansion ratio (100x above 64 KiB, measured against
  original compressed input bytes), filter chain length (8), content-stream operators (500,000),
  total path segments (60,000), emitted SVG elements (60,000), indirect reference resolution depth
  (16), tint-function nodes (256), tint-function stack/op count (64 / 1,024), `DeviceN` colorants
  (32), visited `/Pages` nodes (10,000), CMap entries (`maxCmapEntries`: 65,536, shared with a
  document-wide 8 MiB CMap/font-cache byte budget covering `toUnicode`, code-space ranges,
  `/Differences`, `/Widths`, and cached indirect fonts), shading stops (`maxShadingStops`: 32,
  clamped to 2..9 emitted SVG stops), image dimensions (`maxImageDimension`: 4,096), image pixels
  (`maxImagePixels`: 16,000,000), encoded image bytes (`maxImageBytes`: 8 MiB), document-wide
  decoded text-input bytes (`max(maxSvgOutputBytes * 2, 1024)`), optional-content layer name bytes
  (`min(maxSvgOutputBytes, 4 MiB)` with up to 4,096 cached indirect layers), parsed PDF function
  array values (`max(maxArrayElements * 4, 4,096)` across shadings, color spaces, and images, with
  up to 16,384 cached indirect shadings), and output SVG bytes (15 MiB, fitting within
  `XMLParser::Options` defaults of 65,536 elements and 16 MiB).
- **No dynamic code execution:** No PostScript interpreter for arbitrary programs; only a bounded
  flat stack-machine subset (no nested blocks, loops, strings, or file access) evaluates
  `Separation`/`DeviceN` Type 4 tint-transform functions with checked float-to-integer conversions.
- **No XML or entity injection:** All emitted elements, attributes, and values pass through
  `XMLDocument` and `WriteXmlDocument`, which enforce XML 1.0 validity and escape special
  characters.
- **No encryption bypass or secret logging:** Encrypted PDFs fail immediately with
  `EncryptedPdfUnsupported`; errors report structural failure categories and byte offsets without
  echoing untrusted filter names or keyword bytes.
- **No exceptions or RTTI hazards:** Error propagation uses `donner::Expected<T, AiImportError>`
  and `std::variant` (`PdfValue`); `std::any` and C++ exceptions are not used.

## Testing and Validation

- `//donner/editor/ai_import:ai_import_tests`: unit tests over synthetic in-memory `.ai`/PDF
  fixtures covering header detection, legacy PostScript and encrypted rejection, xref tables, xref
  streams, hybrid `/XRefStm`, object streams, all four stream filters, PNG/TIFF predictors,
  resource-limit enforcement, path/paint/stroke operators, color conversions (including spot colors
  with Type 2 and Type 4 tint transforms), Form XObjects, `CropBox`/`MediaBox`/`Rotate` mapping,
  and round-trip parsing of emitted SVG output with `donner::xml::XMLParser`.
- `//donner/editor/ai_import:ai_import_structured_fuzzer`: libFuzzer target exercising stream
  filters, PDF container parsing, and full `.ai`-to-SVG conversion against arbitrary byte inputs,
  with a checked-in synthetic seed corpus. Automatically soaked by `.github/workflows/fuzz.yml` via
  `fuzz-lane //...`.
- Dependency boundary: `//donner/editor/ai_import` visibility is restricted to
  `//donner/editor/...`, keeping core `//donner/base`, `//donner/svg`, and Donner Tiny builds
  unaffected.

## Dependencies

- `//donner/base` (`Expected`, core utilities)
- `//donner/base/encoding:base64` (for embedded raster data URIs in Milestone 2)
- `//donner/base/xml` and `//donner/base/xml:xml_writer` (`XMLDocument`, `WriteXmlDocument`)
- `//third_party:zlib` (already vendored via `MODULE.bazel`, used for bounded `FlateDecode`)

No new third-party or Rust dependencies are added.
